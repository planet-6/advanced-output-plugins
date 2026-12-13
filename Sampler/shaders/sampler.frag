// Sampler: fills every Advanced Output slice with a colour sampled from the
// input video underneath that slice. Same foundation as Chaser/Random (real
// InputRect corners out of the ScreenSetup XML, one instance for the whole
// wall); the difference is that the colour is not the pixel's own but one
// fetched from fixed points of the slice it belongs to.
//
// SliceData layout -- width = slice count, height = 3, RGBA32F:
//   row 0: (x0, y0, x1, y1)        InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)        InputRect vertices 2 and 3
//   row 2: (minX, minY, maxX, maxY) bounding box, cheap reject only
// A texture rather than uniform arrays because uniform arrays blew past the
// hardware's 4096 fragment-uniform-component limit and silently refused to
// link -- see ../../Chaser/CLAUDE.md.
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

uniform int SampleMode;// 0 = Center, 1 = Average, 2 = Blend
uniform int ColorMode; // 0 = Color, 1 = Luminance
uniform float ShowOriginal;

in vec2 uv;
out vec4 fragColor;

float Cross2( vec2 a, vec2 b )
{
	return a.x * b.y - a.y * b.x;
}

// True for a convex quad regardless of winding: a point is inside iff it lies
// on the same side of all four edges. Verbatim from chaser.frag.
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
// interpolation of the quad a->b->c->d; u runs along a->b, v along a->d.
// Copied verbatim from ../../Tiler/shaders/tiler.frag (not shared -- see the
// root CLAUDE.md), including its two traps:
//  * The u divisor is chosen by the LARGER component of `den`. A fixed den.x
//    is 0 for any slice rotated near 90 degrees, and real walls do contain
//    rotated slices (orientation="-0.72" rad in the user's XML).
//  * k2 near zero is the parallelogram case, where the quadratic degenerates;
//    solving it with the quadratic formula anyway gives 0/0.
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

// Composition pixel (top-left origin, like InputRect) -> input texture uv.
// Undoes the Y flip main() applies; get this wrong and every slice takes its
// colour from the slice mirrored about the horizontal centre line.
vec4 SampleAt( vec2 pixelPos )
{
	vec2 n = pixelPos / max( CanvasSizePx, vec2( 1.0 ) );
	return texture( InputTexture, vec2( n.x, 1.0 - n.y ) * MaxUV );
}

// A corner's sample point, pulled 1.5 px toward the slice centre. Exactly on
// the vertex, linear filtering would average in the texels just OUTSIDE the
// slice -- i.e. a neighbouring slice's colour. 1.5 px along the diagonal puts
// the point over a texel past the edge in both axes, so the filter's footprint
// stays inside. Capped for slices only a few pixels big.
vec2 CornerPoint( vec2 corner, vec2 centre )
{
	vec2  toCentre = centre - corner;
	float len      = length( toCentre );
	return len > 1e-4 ? corner + toCentre / len * min( 1.5, 0.25 * len ) : corner;
}

void main()
{
	vec4 srcColor = texture( InputTexture, uv * MaxUV );
	// Y is flipped on purpose. OpenGL's uv has its origin at the BOTTOM left,
	// while Resolume's Advanced Output XML measures InputRect from the TOP
	// left of the composition. Without this flip every slice is mirrored
	// about the composition's horizontal centre line -- invisible on a
	// vertically symmetric test wall, which is how it survived in Chaser.
	vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;

	// With no slices loaded, blacking the whole layer would be a far worse
	// failure mode than passing the content through untouched.
	if( SliceCount <= 0 )
	{
		fragColor = srcColor;
		return;
	}

	// ---- Find the slice containing this pixel: bounding box first (4
	// compares), the exact quad test only for the survivors. First match
	// wins; the plugin uploads slices smallest-quad-first so a nested slice
	// wins inside itself. ----
	int  hit = -1;
	vec2 v0 = vec2( 0.0 ), v1 = vec2( 0.0 ), v2 = vec2( 0.0 ), v3 = vec2( 0.0 );
	ivec2 gridSpan = SliceGridSpan( pixelPos );
	for( int gk = 0; gk < gridSpan.y; ++gk )
	{
		int i = SliceGridAt( gridSpan.x + gk );
		vec4 bb = texelFetch( SliceData, ivec2( i, 2 ), 0 );
		if( pixelPos.x < bb.x || pixelPos.x > bb.z || pixelPos.y < bb.y || pixelPos.y > bb.w )
			continue;

		vec4 a = texelFetch( SliceData, ivec2( i, 0 ), 0 );
		vec4 b = texelFetch( SliceData, ivec2( i, 1 ), 0 );
		if( PointInQuad( pixelPos, a.xy, a.zw, b.xy, b.zw ) )
		{
			hit = i;
			v0  = a.xy;
			v1  = a.zw;
			v2  = b.xy;
			v3  = b.zw;
			break;
		}
	}

	if( hit < 0 )
	{
		fragColor = ShowOriginal > 0.5 ? srcColor : vec4( 0.0 );
		return;
	}

	// The quad's centre in the bilinear sense, (u,v) = (0.5,0.5) -- which for
	// a parallelogram (any rotated rectangle) is also its geometric centre.
	vec2 centre = 0.25 * ( v0 + v1 + v2 + v3 );

	// Samples are premultiplied, and averaging/blending premultiplied colour
	// is the correct way round: a transparent corner contributes nothing
	// rather than dragging the colour toward black.
	vec4 color;
	if( SampleMode == 0 )
	{
		// Center: one sample at the centre.
		color = SampleAt( centre );
	}
	else
	{
		vec4 c0 = SampleAt( CornerPoint( v0, centre ) );
		vec4 c1 = SampleAt( CornerPoint( v1, centre ) );
		vec4 c2 = SampleAt( CornerPoint( v2, centre ) );
		vec4 c3 = SampleAt( CornerPoint( v3, centre ) );
		if( SampleMode == 1 )
		{
			// Average: centre + 4 corners, equally weighted.
			color = ( SampleAt( centre ) + c0 + c1 + c2 + c3 ) * 0.2;
		}
		else
		{
			// Blend: the four corner colours bilinearly across the slice, in
			// the quad's OWN (u,v) -- so a rotated slice gets a gradient
			// rotated with it, running corner to corner of the slice rather
			// than along the screen's axes.
			vec2 st = InvBilinear( pixelPos, v0, v1, v2, v3 );
			color   = mix( mix( c0, c1, st.x ), mix( c3, c2, st.x ), st.y );
		}
	}

	if( ColorMode == 1 )
	{
		// Rec. 709 luma. Linear in rgb, so taking it of the premultiplied
		// colour gives luma * alpha -- still correctly premultiplied.
		float luma = dot( color.rgb, vec3( 0.2126, 0.7152, 0.0722 ) );
		color      = vec4( vec3( luma ), color.a );
	}

	fragColor = color;
}
