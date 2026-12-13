// Chaser does no per-pixel sequencing math -- ChaserPlugin.cpp already
// resolved, once per frame in C++, which slices are lit and how brightly.
// This shader only finds which slice quad (if any) contains the current
// pixel and multiplies by that slice's precomputed opacity -- and, under
// Scaling Fill/Stretch, re-projects the whole input frame into that slice
// first (see ScaledSample below).
//
// Slice data arrives in a TEXTURE, not uniform arrays. Uniform arrays were
// tried first and hard-failed on real hardware: the driver pads every
// default-block array element to a full vec4, so vec2[1024] + float[256]
// came to 5136 components against an Apple M3 Pro limit of 4096, and the
// program silently refused to link ("Implementation limit of 4096 ...
// exceeded"). A texture has no such limit and scales to any slice count.
//
// SliceData layout -- width = slice count, height = 3, RGBA32F:
//   row 0: (x0, y0, x1, y1)   InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)   InputRect vertices 2 and 3
//   row 2: (opacity, -, -, -)
// All coordinates are composition-pixel space, and the quads can be
// genuinely rotated, so this is a real point-in-convex-quad test rather
// than an axis-aligned bounds check.
uniform sampler2D InputTexture;
uniform vec2 MaxUV;
uniform vec2 CanvasSizePx;
uniform int SliceCount;
uniform sampler2D SliceData;
// Mreza kandidatov (src/SliceGrid.h): za vsako celico platna narascajoc seznam
// stolpcev SliceData, ki piksel v tej celici sploh lahko zadenejo. Zanka spodaj
// gre le cez ta seznam, z istim testom in v istem vrstnem redu kot prej cez
// vse rezine, zato je prvi zadetek (in izhod) isti, cena pa ne raste vec s
// stevilom rezin. Seznam je zgrajen na CPU le ob spremembi geometrije.
uniform isampler2D SliceGridCells;// RG32I na celico: (zacetek v seznamu, stevilo)
uniform isampler2D SliceGridList; // R32I: stolpci, 4096 na vrstico
uniform float SliceGridScale;     // 1 / velikost celice (potenca 2, mnozenje je tocno)
uniform ivec2 SliceGridSize;      // stevilo celic

ivec2 SliceGridSpan( vec2 p )
{
	ivec2 cell = clamp( ivec2( floor( p * SliceGridScale ) ), ivec2( 0 ), SliceGridSize - 1 );
	return texelFetch( SliceGridCells, cell, 0 ).xy;
}

int SliceGridAt( int j )
{
	return texelFetch( SliceGridList, ivec2( j & 4095, j >> 12 ), 0 ).x;
}
// 0 = Mask: the clip stays where it is, slices only cut holes in it.
// 1 = Fill: the whole frame, aspect kept, scaled to COVER each slice (centred,
//     the overflow cropped). 2 = Stretch: the whole frame, aspect ignored.
uniform int Scaling;

in vec2 uv;
out vec4 fragColor;

float Cross2( vec2 a, vec2 b )
{
	return a.x * b.y - a.y * b.x;
}

// True for a convex quad regardless of winding: a point is inside iff it
// lies on the same side of all four edges, i.e. the edge cross products
// never mix positive and negative signs.
bool PointInQuad( vec2 p, vec2 v0, vec2 v1, vec2 v2, vec2 v3 )
{
	float d0 = Cross2( v1 - v0, p - v0 );
	float d1 = Cross2( v2 - v1, p - v1 );
	float d2 = Cross2( v3 - v2, p - v2 );
	float d3 = Cross2( v0 - v3, p - v3 );

	bool hasPos = ( d0 > 0.0 ) || ( d1 > 0.0 ) || ( d2 > 0.0 ) || ( d3 > 0.0 );
	bool hasNeg = ( d0 < 0.0 ) || ( d1 < 0.0 ) || ( d2 < 0.0 ) || ( d3 < 0.0 );
	return !( hasPos && hasNeg );
}

// Inverse bilinear: which (u,v) in [0,1]^2 maps to p under the bilinear
// interpolation of the quad a->b->c->d. Exact for a parallelogram, which is
// what a rotated InputRect actually is, and still correct for a general convex
// quad. u runs along a->b, v runs along a->d.
//
// A verbatim copy of InvBilinear() in ../../Tiler/shaders/tiler.frag (copied,
// not shared, like everything else in this repo). Two traps live in here:
//  * The u divisor is chosen by the LARGER component of `den`. A fixed den.x
//    is 0 for any slice rotated near 90 degrees -- and the user's walls really
//    do contain those (HalaTivoli has orientation="1.5707..." slices), so a
//    fixed choice is a division by zero on real hardware, not a theoretical one.
//  * k2 near zero is the parallelogram case, where the quadratic degenerates.
//    Solving it with the quadratic formula anyway gives 0/0.
vec2 InvBilinear( vec2 p, vec2 a, vec2 b, vec2 c, vec2 d )
{
	vec2  e = b - a;
	vec2  f = d - a;
	vec2  g = a - b + c - d;
	vec2  h = p - a;

	float k2 = Cross2( g, f );
	float k1 = Cross2( e, f ) + Cross2( h, g );
	float k0 = Cross2( h, e );

	float v;
	if( abs( k2 ) < 1e-5 )
	{
		v = -k0 / ( abs( k1 ) < 1e-9 ? 1e-9 : k1 );
	}
	else
	{
		float disc = k1 * k1 - 4.0 * k0 * k2;
		v          = ( -k1 + sqrt( max( disc, 0.0 ) ) ) / ( 2.0 * k2 );
	}

	vec2  den = e + g * v;
	float u   = ( abs( den.x ) > abs( den.y ) ) ? ( h.x - f.x * v ) / den.x
	                                            : ( h.y - f.y * v ) / den.y;

	return clamp( vec2( u, v ), 0.0, 1.0 );
}

// Fill / Stretch: the colour of the WHOLE input frame re-projected into slice
// `i`, at composition pixel p (top-left origin). Only ever called for the one
// slice that contains p, after the hit loop, so a wall costs N cheap
// point-in-quad tests plus one solve -- not N solves.
vec4 ScaledSample( int i, vec2 p )
{
	vec4 a  = texelFetch( SliceData, ivec2( i, 0 ), 0 );
	vec4 b  = texelFetch( SliceData, ivec2( i, 1 ), 0 );
	vec2 v0 = a.xy, v1 = a.zw, v2 = b.xy, v3 = b.zw;

	// Resolume writes InputRect as the slice's own top-left, top-right,
	// bottom-right, bottom-left (clockwise on screen, y down) -- checked in the
	// user's real XML, rotated slices included. If a quad ever arrives wound
	// the other way, InvBilinear would silently swap u and v and transpose the
	// picture, so the winding is normalised first by swapping v1/v3: v0 stays
	// the slice's top-left either way. Same technique as Tiler and Outliner.
	float area2 = Cross2( v1 - v0, v2 - v0 ) + Cross2( v2 - v0, v3 - v0 );
	vec2  q1 = v1, q3 = v3;
	if( area2 < 0.0 )
	{
		q1 = v3;
		q3 = v1;
	}

	// (u,v) along the slice's OWN axes: u from its left edge to its right, v
	// from its top edge to its bottom. A rotated slice therefore gets the
	// picture along its own axes, which is what lands upright on the panel
	// that slice feeds.
	vec2 local = InvBilinear( p, v0, q1, v2, q3 );

	if( Scaling == 1 )
	{
		// Fill = "cover": scale the frame until it covers the slice in both
		// directions, keep its aspect, centre it, crop what overflows. The
		// slice's aspect comes from its real edge lengths (mean of opposite
		// edges), never its bounding box -- a 30 degree slice's bbox has a
		// completely different aspect. The input frame's aspect is the
		// canvas's: Mask shows it 1:1 on the canvas, so that is the shape the
		// picture really has.
		float wPx         = 0.5 * ( length( q1 - v0 ) + length( v2 - q3 ) );
		float hPx         = 0.5 * ( length( q3 - v0 ) + length( v2 - q1 ) );
		float sliceAspect = wPx / max( hPx, 1e-6 );
		float frameAspect = CanvasSizePx.x / max( CanvasSizePx.y, 1e-6 );
		// The fraction of the frame that stays visible along each axis: the
		// frame's height fits a wider-than-slice frame (its sides crop), its
		// width fits a taller one (top and bottom crop).
		vec2 visible = ( frameAspect > sliceAspect ) ? vec2( sliceAspect / frameAspect, 1.0 )
		                                             : vec2( 1.0, frameAspect / sliceAspect );
		local = 0.5 + ( local - 0.5 ) * visible;
	}

	// local is top-left based like InputRect; the texture's t runs UP, so it is
	// flipped exactly once, here -- the same top-left vs bottom-left trap as
	// pixelPos in main(). Dropping it shows every slice's picture upside down.
	// textureLod, not texture: this runs in non-uniform control flow (only
	// where a slice was hit), where implicit derivatives are undefined.
	return textureLod( InputTexture, vec2( local.x, 1.0 - local.y ) * MaxUV, 0.0 );
}

void main()
{
	vec4 srcColor = texture( InputTexture, uv * MaxUV );
	// Y is flipped on purpose. OpenGL's uv has its origin at the BOTTOM
	// left, while Resolume's Advanced Output XML measures InputRect from
	// the TOP left of the composition. Without this flip every slice is
	// mirrored about the composition's horizontal centre line -- which is
	// invisible on a vertically symmetric test wall (the reason it went
	// unnoticed) and blatantly wrong the moment the wall isn't.
	vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;

	// Pixels covered by no slice are masked out, matching the real
	// product's Mask mode. SliceCount == 0 is the deliberate exception:
	// with no slices loaded, blacking the whole layer would be a far worse
	// failure mode than passing the content through untouched.
	float opacityMultiplier = ( SliceCount > 0 ) ? 0.0 : 1.0;
	int   hit               = -1;
	ivec2 gridSpan = SliceGridSpan( pixelPos );
	for( int gk = 0; gk < gridSpan.y; ++gk )
	{
		int i = SliceGridAt( gridSpan.x + gk );
		vec4 a = texelFetch( SliceData, ivec2( i, 0 ), 0 );
		vec4 b = texelFetch( SliceData, ivec2( i, 1 ), 0 );
		if( PointInQuad( pixelPos, a.xy, a.zw, b.xy, b.zw ) )
		{
			opacityMultiplier = texelFetch( SliceData, ivec2( i, 2 ), 0 ).r;
			hit               = i;
			break;// first-match-wins; the plugin uploads slices smallest-quad-first so a nested slice wins inside itself
		}
	}

	// Fill/Stretch only change WHAT colour the containing slice shows, never
	// whether or how brightly it is lit: the gate above is untouched, and Mask
	// (Scaling 0) never enters here, so its output is the old one bit for bit.
	// Outside every slice nothing is re-projected -- those pixels are masked
	// to 0 regardless -- and SliceCount 0 keeps passing the clip through.
	if( Scaling != 0 && hit >= 0 )
		srcColor = ScaledSample( hit, pixelPos );

	fragColor = srcColor * opacityMultiplier;// valid for premultiplied-alpha input
}
