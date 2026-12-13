// Wiper: on each step of the chosen sequence, a gradient band sweeps across
// the slices of that step, each slice in its OWN local direction. Sibling of
// ../../Chaser/ (same "read the ScreenSetup XML from disk, one instance for
// the whole wall" foundation) and of ../../Tiler/, whose InvBilinear it copies:
// a wipe along a rotated slice's own axis needs a real 2D coordinate local to
// the slice, not a composition-space x or y.
//
// All timing is resolved once per frame in WiperPlugin.cpp (WipeMath.cpp):
// which wipes are running over which slice, where each edge is, which way it
// travels. This shader only finds the containing slice, derives the slice-local
// coordinate and draws the band.
//
// SliceData layout -- width = slice count, height = 5, RGBA32F:
//   row 0: (x0, y0, x1, y1)              InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)              InputRect vertices 2 and 3
//   row 2: (edge0, edge1, edge2, edge3)  edge position of up to 4 running wipes, < 0 = none
//   row 3: (rev0, rev1, rev2, rev3)      1 = that wipe travels the other way
//   row 4: (axis, mirror, -, -)          axis 0 = U (v0->v1), 1 = V (v0->v3)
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

// Band trailing length in slice-local units (Length mapped in C++; the
// per-slice pixel floor is applied below in EffectiveTail).
uniform float Tail;
uniform float ShowOriginal;

in vec2 uv;
out vec4 fragColor;

float Cross2( vec2 a, vec2 b )
{
	return a.x * b.y - a.y * b.x;
}

// True for a convex quad regardless of winding: a point is inside iff it lies
// on the same side of all four edges, i.e. the edge cross products never mix
// positive and negative signs.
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

// Copied verbatim from ../../Tiler/shaders/tiler.frag -- read its comment
// there before touching it. Inverse bilinear: which (u,v) in [0,1]^2 maps to p
// under the bilinear interpolation of the quad a->b->c->d. u runs along a->b,
// v along a->d. The u divisor is chosen by the LARGER component of `den`
// (a fixed den.x divides by zero on a slice rotated near 90 degrees), and k2
// near zero is the parallelogram case -- the common one, since a rotated
// InputRect is a parallelogram.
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

// wipe::EffectiveTail() in ../src/WipeMath.cpp: never thinner than 1.5 px
// along the wipe, or a Length-0 band on a narrow slice falls between two pixel
// centres and the slice shows nothing.
float EffectiveTail( float extentPx )
{
	return max( Tail, 1.5 / max( extentPx, 1.0 ) );
}

// wipe::Brightness() in ../src/WipeMath.cpp, line for line: 1 at the edge,
// falling linearly to 0 over `tail` behind it, 0 ahead of it.
float WipeBand( float along, float edge, float tail )
{
	float d = edge - along;
	if( d < 0.0 || d > tail )
		return 0.0;
	return 1.0 - d / max( tail, 1e-6 );
}

void main()
{
	vec4 srcColor = texture( InputTexture, uv * MaxUV );
	// Y is flipped on purpose. OpenGL's uv has its origin at the BOTTOM left,
	// while Resolume's Advanced Output XML measures InputRect from the TOP left
	// of the composition. Without this flip every slice is mirrored about the
	// composition's horizontal centre line -- invisible on a vertically
	// symmetric wall, which is how it once survived in Chaser.
	vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;

	// With no slices loaded, blacking the whole layer would be a far worse
	// failure mode than passing the content through untouched (Chaser's rule).
	if( SliceCount <= 0 )
	{
		fragColor = srcColor;
		return;
	}

	int  hit = -1;
	vec2 v0, v1, v2, v3;
	ivec2 gridSpan = SliceGridSpan( pixelPos );
	for( int gk = 0; gk < gridSpan.y; ++gk )
	{
		int i = SliceGridAt( gridSpan.x + gk );
		vec4 a = texelFetch( SliceData, ivec2( i, 0 ), 0 );
		vec4 b = texelFetch( SliceData, ivec2( i, 1 ), 0 );
		if( PointInQuad( pixelPos, a.xy, a.zw, b.xy, b.zw ) )
		{
			hit = i;
			v0  = a.xy;
			v1  = a.zw;
			v2  = b.xy;
			v3  = b.zw;
			break;// first-match-wins; the plugin uploads slices smallest-quad-first so a nested slice wins inside itself
		}
	}

	if( hit < 0 )
	{
		// Outside every slice nothing is wiped. Show Original lets the clip
		// through there; off, the effect doubles as a wall mask.
		fragColor = ( ShowOriginal > 0.5 ) ? srcColor : vec4( 0.0 );
		return;
	}

	vec4 edges = texelFetch( SliceData, ivec2( hit, 2 ), 0 );
	vec4 revs  = texelFetch( SliceData, ivec2( hit, 3 ), 0 );
	vec4 dir   = texelFetch( SliceData, ivec2( hit, 4 ), 0 );

	// Normalise the winding before the inverse, exactly as Tiler does: if
	// v0->v1->v2->v3 runs anticlockwise on screen (y down), InvBilinear would
	// silently swap U and V and every horizontal wipe would turn vertical on
	// somebody else's screen setup. WipeMath.cpp's SliceExtent() makes the same
	// swap, so the C++ "long side" and this U agree.
	float area2 = Cross2( v1 - v0, v2 - v0 ) + Cross2( v2 - v0, v3 - v0 );
	vec2  q1 = v1, q3 = v3;
	if( area2 < 0.0 )
	{
		q1 = v3;
		q3 = v1;
	}
	vec2 local = InvBilinear( pixelPos, v0, q1, v2, q3 );

	float x = ( dir.x < 0.5 ) ? local.x : local.y;
	// The slice's length along the wipe, in pixels (Tiler's edge averages),
	// halved for a mirror, which covers each half separately.
	float extentPx = ( dir.x < 0.5 ) ? 0.5 * ( length( q1 - v0 ) + length( v2 - q3 ) )
	                                 : 0.5 * ( length( q3 - v0 ) + length( v2 - q1 ) );
	if( dir.y > 0.5 )
	{
		x = abs( 2.0 * x - 1.0 );// mirror: from the centre outwards
		extentPx *= 0.5;
	}
	float tail = EffectiveTail( extentPx );

	float lit = 0.0;
	for( int j = 0; j < 4; ++j )
	{
		float edge = edges[ j ];
		if( edge < 0.0 )
			continue;
		float along = ( revs[ j ] > 0.5 ) ? 1.0 - x : x;
		lit         = max( lit, WipeBand( along, edge, tail ) );
	}

	fragColor = srcColor * lit;// valid for premultiplied-alpha input
}
