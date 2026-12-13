// Delayer: the chosen sequence's step becomes a time offset. Sibling of
// ../../Chaser/ (same "read the ScreenSetup XML from disk, one instance for
// the whole wall" foundation).
//
// Everything is decided once per frame in DelayerPlugin.cpp (DelayMath.cpp):
// which past frame each slice shows, and where that frame lives in the
// history. This shader only finds the containing slice and samples it -- one
// pass, every delay step in the same draw.
//
// SliceData layout -- width = slice count, height = 3, RGBA32F:
//   row 0: (x0, y0, x1, y1)              InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)              InputRect vertices 2 and 3
//   row 2: (show, chunk, layer, age)     show 0 = in no step (treated like
//                                        outside every slice), 1 = live input,
//                                        2 = history frame Ring<chunk>[layer];
//                                        age is for diagnostics only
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
uniform float ShowOriginal;

// The history: up to 10 GL_TEXTURE_2D_ARRAY chunks (DelayMath.h kMaxChunks),
// each on its own texture unit. Separate samplers and a constant-index branch,
// never a sampler array indexed by a per-pixel value: GLSL 4.10 only allows
// dynamically uniform indices into sampler arrays, and neighbouring slices
// routinely live in different chunks.
uniform sampler2DArray Ring0;
uniform sampler2DArray Ring1;
uniform sampler2DArray Ring2;
uniform sampler2DArray Ring3;
uniform sampler2DArray Ring4;
uniform sampler2DArray Ring5;
uniform sampler2DArray Ring6;
uniform sampler2DArray Ring7;
uniform sampler2DArray Ring8;
uniform sampler2DArray Ring9;

in vec2 uv;
out vec4 fragColor;

float Cross2( vec2 a, vec2 b )
{
	return a.x * b.y - a.y * b.x;
}

// True for a convex quad regardless of winding: a point is inside iff it lies
// on the same side of all four edges, i.e. the edge cross products never mix
// positive and negative signs. Verbatim from ../../Chaser/shaders/chaser.frag.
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

// textureLod, not texture: this runs inside the per-slice branch (non-uniform
// control flow), where implicit derivatives are undefined. The history has no
// mipmaps, so level 0 is exactly what texture() would read.
vec4 SampleHistory( int chunk, float layer )
{
	vec3 c = vec3( uv, layer );
	if( chunk == 0 ) return textureLod( Ring0, c, 0.0 );
	if( chunk == 1 ) return textureLod( Ring1, c, 0.0 );
	if( chunk == 2 ) return textureLod( Ring2, c, 0.0 );
	if( chunk == 3 ) return textureLod( Ring3, c, 0.0 );
	if( chunk == 4 ) return textureLod( Ring4, c, 0.0 );
	if( chunk == 5 ) return textureLod( Ring5, c, 0.0 );
	if( chunk == 6 ) return textureLod( Ring6, c, 0.0 );
	if( chunk == 7 ) return textureLod( Ring7, c, 0.0 );
	if( chunk == 8 ) return textureLod( Ring8, c, 0.0 );
	return textureLod( Ring9, c, 0.0 );
}

void main()
{
	vec4 live = texture( InputTexture, uv * MaxUV );

	// No slices loaded at all: pass the clip through untouched (Chaser's rule),
	// so a missing XML reads as "no effect", not as a black wall.
	if( SliceCount <= 0 )
	{
		fragColor = live;
		return;
	}

	// InputRect is measured from the TOP left of the composition; OpenGL's uv
	// origin is the BOTTOM left. Without the flip every slice is mirrored about
	// the horizontal centre line (root CLAUDE.md). Only the hit test flips: the
	// history layers keep the input's own orientation, so they are sampled
	// with the unflipped uv, exactly like the input.
	vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;

	// First match wins; the C++ side uploads slices smallest quad first, so a
	// nested slice wins inside itself.
	ivec2 gridSpan = SliceGridSpan( pixelPos );
	for( int gk = 0; gk < gridSpan.y; ++gk )
	{
		int i = SliceGridAt( gridSpan.x + gk );
		vec4 a = texelFetch( SliceData, ivec2( i, 0 ), 0 );
		vec4 b = texelFetch( SliceData, ivec2( i, 1 ), 0 );
		if( PointInQuad( pixelPos, a.xy, a.zw, b.xy, b.zw ) )
		{
			vec4 s = texelFetch( SliceData, ivec2( i, 2 ), 0 );
			if( s.x > 1.5 )
				fragColor = SampleHistory( int( s.y + 0.5 ), s.z );
			else if( s.x > 0.5 )
				fragColor = live;
			else
				fragColor = live * ShowOriginal;
			return;
		}
	}

	// Outside every slice: the clip (Show Original) or black.
	fragColor = live * ShowOriginal;
}
