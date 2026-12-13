// Tiler: draws an animated grid of pixel tiles INSIDE every Advanced Output
// slice. Sibling of ../../Outliner/, same foundation (real InputRect corners
// out of the ScreenSetup XML, one instance for the whole wall, closed-form
// arithmetic instead of ray-marching), but where Outliner needs only two
// scalars per fragment -- distance to the boundary and a perimeter coordinate
// -- Tiler needs a genuine 2D coordinate LOCAL to the slice, so a grid can be
// laid over it. That inverse mapping (InvBilinear below) is the one piece of
// maths that exists nowhere else in this repo.
//
// SliceData layout -- width = slice count (up to 1024), height = 4, RGBA32F:
//   row 0: (x0, y0, x1, y1)                     InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)                     InputRect vertices 2 and 3
//   row 2: (gate, fanOffset, sliceKey, -)       resolved in TilerPlugin.cpp
//   row 3: (minX, minY, maxX, maxY)             bounding box, cheap reject only
// A texture rather than uniform arrays because uniform arrays blew past the
// hardware's 4096 fragment-uniform-component limit and silently refused to
// link -- see ../src/TilerPlugin.cpp.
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

uniform float TileSizePx;
uniform int ColorSource;// 0 = Pattern, 1 = Sample
uniform int Mode;       // 0 = Rainbow, 1 = Minimal, 2 = Texture, 3 = Matrix

// Already the SUM of the Phase param and the free-running Speed clock,
// combined in C++ -- see TilerPlugin.cpp for why Speed is not a multiplier on
// Phase (Outliner made exactly that mistake: it does nothing when Phase is
// static, and jumps at the loop point when Phase is animated).
uniform float Phase;
uniform float Length;
// Quantised in C++ from the 0..1 Seed slider. An int rather than a uint
// because ffglex::FFGLShader::Set has no unsigned overload; it is only ever
// non-negative, and the shader casts it back.
uniform int Seed;
uniform float Randomise;
uniform float FanComp;
uniform float MirrorSliceX;
uniform float MirrorSliceY;

uniform vec4 TileColor;

uniform float Shape;// 0 = Square, 1 = Circle
uniform float Radius;
uniform float Softness;
uniform float EdgeOnly;

uniform float GridSizePx;
uniform vec4 GridColor;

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

// Inverse bilinear: which (u,v) in [0,1]^2 maps to p under the bilinear
// interpolation of the quad a->b->c->d. Exact for a parallelogram, which is
// what a rotated InputRect actually is, and still correct for a general convex
// quad. u runs along a->b, v runs along a->d.
//
// Two traps live in here:
//  * The u divisor is chosen by the LARGER component of `den`. A fixed den.x
//    is 0 for any slice rotated near 90 degrees -- and the user's wall really
//    does contain rotated slices (orientation="-0.72" rad, confirmed in the
//    XML), so a fixed choice produces a division by zero on real hardware, not
//    a theoretical one.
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

// Ported from StableHash01() in ../src/TilerPlugin.cpp, deliberately a
// DETERMINISTIC hash rather than any kind of RNG: the same composition
// reopened later, on any machine, must come back with the identical scatter or
// a saved look doesn't survive being saved. (../../Random/ has the opposite
// requirement and correctly uses a real mt19937 -- not the same case, don't
// unify them.)
float Hash01( uvec3 v )
{
	uint x = v.x * 2654435761u ^ v.y * 2246822519u ^ v.z * 3266489917u;
	x ^= x >> 16;
	x *= 2246822519u;
	x ^= x >> 13;
	x *= 3266489917u;
	x ^= x >> 16;
	return float( x ) / 4294967296.0;
}

vec3 hsv2rgb( float h, float s, float v )
{
	vec3 k = vec3( 1.0, 2.0 / 3.0, 1.0 / 3.0 );
	vec3 p = abs( fract( h + k ) * 6.0 - 3.0 );
	return v * mix( vec3( 1.0 ), clamp( p - 1.0, 0.0, 1.0 ), s );
}

// Composition pixel -> input texture uv, undoing the Y flip main() applies.
// Used by Mode = Texture to sample the clip at a tile's CENTRE rather than at
// this fragment, which is what makes it read as a mosaic instead of a copy.
vec2 PixelToTexUV( vec2 pixelPos )
{
	vec2 n = pixelPos / max( CanvasSizePx, vec2( 1.0 ) );
	return vec2( n.x, 1.0 - n.y ) * MaxUV;
}

void main()
{
	vec2 texUV = uv * MaxUV;

	// The host feeds premultiplied colors; unpremultiply so the color math
	// below is straight, then premultiply again at the end.
	vec4  srcPremul = texture( InputTexture, texUV );
	vec3  srcRGB    = srcPremul.a > 0.0001 ? srcPremul.rgb / srcPremul.a : vec3( 0.0 );
	float srcA      = srcPremul.a;

	// Y is flipped on purpose. OpenGL's uv has its origin at the BOTTOM left,
	// while Resolume's Advanced Output XML measures InputRect from the TOP
	// left of the composition. Without this flip every slice is mirrored about
	// the composition's horizontal centre line -- invisible on a vertically
	// symmetric test wall, which is exactly why it survived so long in Chaser.
	vec2 pixelPos = vec2( uv.x, 1.0 - uv.y ) * CanvasSizePx;

	// With no slices loaded, blacking the whole layer would be a far worse
	// failure mode than passing the content through untouched.
	if( SliceCount <= 0 )
	{
		fragColor = srcPremul;
		return;
	}

	// ---- Find the slice containing this pixel ----
	// Bounding box first (4 compares), quad test only for the few survivors.
	// On an 80-slice wall almost every pixel is rejected by the box, so the
	// per-pixel cost is dominated by the compares, not the cross products.
	int  hit = -1;
	vec2 v0 = vec2( 0.0 ), v1 = vec2( 0.0 ), v2 = vec2( 0.0 ), v3 = vec2( 0.0 );
	vec4 anim = vec4( 0.0 );
	ivec2 gridSpan = SliceGridSpan( pixelPos );
	for( int gk = 0; gk < gridSpan.y; ++gk )
	{
		int i = SliceGridAt( gridSpan.x + gk );
		vec4 bb = texelFetch( SliceData, ivec2( i, 3 ), 0 );
		if( pixelPos.x < bb.x || pixelPos.x > bb.z || pixelPos.y < bb.y || pixelPos.y > bb.w )
			continue;

		vec4 a = texelFetch( SliceData, ivec2( i, 0 ), 0 );
		vec4 b = texelFetch( SliceData, ivec2( i, 1 ), 0 );
		if( PointInQuad( pixelPos, a.xy, a.zw, b.xy, b.zw ) )
		{
			hit  = i;
			v0   = a.xy;
			v1   = a.zw;
			v2   = b.xy;
			v3   = b.zw;
			anim = texelFetch( SliceData, ivec2( i, 2 ), 0 );
			break;// first-match-wins; the plugin uploads slices smallest-quad-first so a nested slice wins inside itself
		}
	}

	if( hit < 0 )
	{
		// Outside every slice there is nothing to tile. Show Original still has
		// to let the clip through, otherwise the effect would double as a slice
		// mask even when the user asked to see the picture.
		fragColor = ( ShowOriginal > 0.5 ) ? srcPremul : vec4( 0.0 );
		return;
	}

	// ---- Everything below runs for the ONE containing slice only ----
	// Keeping it out of the loop above is what makes an 80-slice wall
	// affordable: N cheap rejects plus one exact derivation, not N derivations.

	// Whether v0->v1->v2->v3 runs clockwise on screen depends on the winding
	// Resolume happened to write into the XML, which is not guaranteed. Feed
	// InvBilinear a known winding, otherwise it silently swaps the roles of u
	// and v and every axis-dependent control (Mirror Slice X vs Y, the tile
	// grid's aspect) inverts on somebody else's screen setup. That is precisely
	// the class of quiet mirroring that already cost Chaser a full round of
	// work. Composition space has y pointing DOWN, so a POSITIVE signed area is
	// clockwise as seen on the output.
	float area2 = Cross2( v1 - v0, v2 - v0 ) + Cross2( v2 - v0, v3 - v0 );
	vec2  q1 = v1, q3 = v3;
	if( area2 < 0.0 )
	{
		q1 = v3;
		q3 = v1;
	}

	vec2 local = InvBilinear( pixelPos, v0, q1, v2, q3 );

	// ---- Tile grid ----
	// Tile Size is in COMPOSITION pixels, matching the original: a tile stays
	// square whatever shape the slice is, and a bigger slice simply gets more
	// tiles. Sizes come from the edge lengths rather than an uploaded row --
	// two length() calls are cheaper than a fifth texture row.
	float wPx = 0.5 * ( length( q1 - v0 ) + length( v2 - q3 ) );
	float hPx = 0.5 * ( length( q3 - v0 ) + length( v2 - q1 ) );

	float tsz       = max( TileSizePx, 1.0 );
	vec2  tileF     = vec2( local.x * wPx, local.y * hPx ) / tsz;
	// The tile count is taken with a tolerance of 1 % of a tile. length() on
	// the GPU returns e.g. 380 as 380.00003, so without it a slice that is an
	// EXACT multiple of Tile Size got a phantom last row/column 0 px tall in
	// the count: Edge Only then treated the phantom as the edge and dropped the
	// real last row/column (a 520x380 slice at Tile 20 lost its bottom row, a
	// 500x300 its right column), and Rainbow's diagonal and the Mirror Slice
	// fold were normalised by one tile too many. A sliver under 1 % of a tile
	// is not a tile of its own: its pixels fall into the last real tile via the
	// clamp below. Matrix's row count uses this same tileCount (it had the
	// same tolerance first, see Tiler/CLAUDE.md).
	ivec2 tileCount = max( ivec2( ceil( vec2( wPx, hPx ) / tsz - 0.01 ) ), ivec2( 1 ) );
	ivec2 tileId    = clamp( ivec2( floor( tileF ) ), ivec2( 0 ), tileCount - 1 );
	vec2  inTile    = fract( tileF );

	// Edge Only keeps the outermost ring of the grid, and only cells that fit
	// inside the slice whole -- the docs say "fully visible", and the last
	// column/row is clipped whenever the slice isn't an exact multiple of Tile
	// Size. Evaluated on the true tile id, before the mirror folds it.
	bool onEdge = ( tileId.x == 0 ) || ( tileId.y == 0 ) ||
	              ( tileId.x == tileCount.x - 1 ) || ( tileId.y == tileCount.y - 1 );
	bool whole = ( float( tileId.x + 1 ) * tsz <= wPx + 0.5 ) &&
	             ( float( tileId.y + 1 ) * tsz <= hPx + 0.5 );
	float edgeKeep = ( EdgeOnly > 0.5 ) ? ( ( onEdge && whole ) ? 1.0 : 0.0 ) : 1.0;

	// Mirror Slice X/Y folds the tile id about the middle of the slice, so the
	// two halves draw the identical pattern -- "mirror every slice to bring
	// some symmetry into your show". It moves the PATTERN, never the geometry.
	ivec2 patternId = tileId;
	if( MirrorSliceX > 0.5 )
		patternId.x = min( patternId.x, tileCount.x - 1 - patternId.x );
	if( MirrorSliceY > 0.5 )
		patternId.y = min( patternId.y, tileCount.y - 1 - patternId.y );

	// anim.z is the slice's pattern key: normally its index, but with Mirror
	// Comp on it is shared with the slice mirrored across the wall, so the two
	// halves of the wall play the same thing. Resolved in C++ (TilerPlugin.cpp)
	// because it needs every slice's centroid, which this shader doesn't have.
	uvec3 key = uvec3( uint( patternId.x ), uint( patternId.y ), uint( anim.z ) + uint( Seed ) );

	// ---- Per-tile animation ----
	// Each tile's phase is offset by a stable hash (Randomise, no spatial
	// structure) plus its slice's distance from the wall centre (Fan Comp,
	// which is pure spatial structure). Both are STATIC spread controls:
	// animate either and it jumps at the loop point, because each offset is a
	// different non-integer fraction of a cycle. Phase is the thing to animate.
	//
	// Randomise is the FRACTION of tiles knocked off the global beat, not an
	// amplitude -- the docs say it "brings in some variation via offsetting
	// SOME tiles to the global phase. Controlled chaos." One hash decides
	// whether this tile is scattered at all, a second by how much. At 0.5 that
	// means half the wall still pulses on the beat while the other half does
	// its own thing, which is the musically useful middle.
	//
	// Scaling a single hash by Randomise (the first version) moved EVERY tile
	// but confined them all to a sub-range of the cycle, so the whole slider
	// read as "beaty, slightly less beaty" and 0 left the entire wall blinking
	// in perfect lockstep -- reported by the user as "vsi kvadratki startajo na
	// isto dobo". Measured: at Randomise 0 the lit fraction swings 100% -> 0%
	// across a cycle; here it holds at ~22% for any phase.
	float scattered = step( 1.0 - Randomise, Hash01( key + uvec3( 19u, 83u, 41u ) ) );
	float off       = scattered * Hash01( key ) + FanComp * anim.y;
	float ph        = fract( Phase + off );

	// The tile's life over its phase: full at the start, tapering out over
	// Length. Short Length goes blinky, long Length takes its time. Same shape
	// as Outliner's lineMask(), and fract() above keeps it seamless at 1->0.
	float life = 1.0 - smoothstep( 0.0, max( Length, 1e-4 ), ph );

	// ---- Matrix: digital rain, one drop per tile COLUMN ----
	// The only mode that isn't a per-tile envelope: every tile of a column
	// shares one falling head, and a tile's brightness is how far behind that
	// head it is. Everything below is keyed on the column, so it costs a few
	// hashes per pixel and no loop.
	//
	//  * Phase (+ Speed) drives the fall. One 0..1 sweep of the column's own
	//    fract() is one complete drop -- head enters at the top row, tail has
	//    fully left the bottom row before it wraps -- so the loop point is
	//    seamless, the same promise Phase makes in every other mode.
	//  * Randomise is the FRACTION of columns knocked off the shared beat,
	//    same shape as the per-tile Randomise above: at 0 every column falls in
	//    lockstep (one band sweeping down the slice), at 1 every column has its
	//    own offset. Scattered columns also get an integer rate of 1 or 2 drops
	//    per cycle -- an integer, so the loop point stays seamless.
	//  * Seed shuffles the column offsets (it is part of the key); Fan Comp
	//    staggers whole slices by their distance from the wall centre.
	//  * Length is the tail as a fraction of the column (at least one tile).
	//  * "Down" is the slice's own v axis (v0 -> v3), so on a rotated slice the
	//    rain falls along the slice, not along the screen. Mirror Slice Y folds
	//    the rows, so the rain then falls from both ends into the middle.
	bool matrixHead = false;
	if( Mode == 3 )
	{
		uvec3 colKey     = uvec3( uint( patternId.x ), 7919u, uint( anim.z ) + uint( Seed ) );
		float colScatter = step( 1.0 - Randomise, Hash01( colKey + uvec3( 19u, 83u, 41u ) ) );
		float colOff     = colScatter * Hash01( colKey ) + FanComp * anim.y;
		float rate       = 1.0 + colScatter * floor( Hash01( colKey + uvec3( 3u, 5u, 7u ) ) * 2.0 );

		// The row count must not include a phantom row: length() on the GPU
		// returns e.g. 380 as 380.00003, and on a slice that is an exact
		// multiple of Tile Size the drop would spend part of every cycle falling
		// through a 0 px row -- measured as the head running one row late.
		// tileCount carries the tolerance that prevents it (it was introduced
		// here first, as ceil( hPx / tsz - 0.01 ), which is exactly tileCount.y).
		int   rowsAll = tileCount.y;
		int   rows    = ( MirrorSliceY > 0.5 ) ? ( rowsAll + 1 ) / 2 : rowsAll;
		float tail    = max( 1.0, Length * float( rows ) );
		float headPos = fract( Phase * rate + colOff ) * ( float( rows ) + tail );
		// 0..1 = this tile is the head; 1..1+tail = the fading trail; < 0 the
		// drop hasn't reached it yet.
		float behind = headPos - float( patternId.y );
		float trail  = ( behind < 0.0 ) ? 0.0 : clamp( 1.0 - max( behind - 1.0, 0.0 ) / tail, 0.0, 1.0 );
		matrixHead   = behind >= 0.0 && behind < 1.0;

		// A static per-tile brightness so the trail reads as a column of
		// different glyphs rather than a smooth gradient. Static on purpose: a
		// variation that changed per cycle would jump when the host loops Phase.
		float glyph = matrixHead ? 1.0 : 0.55 + 0.45 * Hash01( key + uvec3( 11u, 23u, 37u ) );
		life        = trail * glyph;
	}

	// ---- Tile shape ----
	// shapeD is 0 at the cell's centre and 1 at the cell's edge, so Radius 1
	// fills the cell exactly and Softness widens the transition inward.
	vec2  cc     = inTile - 0.5;
	float shapeD = ( Shape < 0.5 ) ? max( abs( cc.x ), abs( cc.y ) ) * 2.0
	                               : length( cc ) * 2.0;
	float r      = max( Radius, 0.0 );
	float soft   = max( Softness, 1e-3 );
	float mask   = 1.0 - smoothstep( r - soft, r, shapeD );

	// ---- Tile colour ----
	vec3 tileRGB;
	if( ColorSource == 1 )
	{
		// Sample: the clip's own colour at THIS pixel -- sharp, the tiles just
		// carve the content up.
		tileRGB = srcRGB;
	}
	else if( Mode == 0 )// Rainbow
	{
		// Hue walks the tile's own diagonal so the spectrum sweeps across the
		// slice rather than flickering per tile, and rides the same phase the
		// life envelope does so it travels with the animation.
		//
		// Normalised by the slice's tile count rather than stepped by a fixed
		// amount per tile: one traverse of the diagonal is one full hue cycle at
		// ANY Tile Size. A fixed step makes a coarse slice show a sliver of the
		// spectrum and a fine one wrap round several times, so "Rainbow" would
		// mean something different every time Tile Size moved.
		float diag = float( patternId.x + patternId.y ) /
		             float( max( tileCount.x + tileCount.y - 1, 1 ) );
		tileRGB = hsv2rgb( fract( diag + Phase + off ), 1.0, 1.0 );
	}
	else if( Mode == 1 )// Minimal
	{
		// One uniform colour, with a minority of tiles turned up -- "colors all
		// tiles in a uniform color and turns up the brightness for some tiles".
		// A second, independent hash so the bright tiles aren't the same ones
		// Randomise already offset.
		float pick  = Hash01( key + uvec3( 7u, 13u, 29u ) );
		float boost = ( pick > 0.85 ) ? 1.0 : 0.4;
		tileRGB     = TileColor.rgb * boost;
	}
	else if( Mode == 2 )// Texture
	{
		// Sample the clip once at the tile's CENTRE and flood the whole cell
		// with it: a blocky mosaic of the source. This is the difference from
		// ColorSource = Sample above, which is per-pixel; the original panel
		// carries both and they deliberately overlap.
		vec2 centre01 = ( vec2( tileId ) + 0.5 ) * tsz / max( vec2( wPx, hPx ), vec2( 1.0 ) );
		centre01      = clamp( centre01, 0.0, 1.0 );
		vec2 centrePx = v0 + ( q1 - v0 ) * centre01.x + ( q3 - v0 ) * centre01.y;

		vec4 tap = texture( InputTexture, PixelToTexUV( centrePx ) );
		tileRGB  = tap.a > 0.0001 ? tap.rgb / tap.a : vec3( 0.0 );
	}
	else// Matrix
	{
		// Tile Color is the tint of the trail; the head burns towards white,
		// the way a fresh glyph does on the original. The brightness itself is
		// in `life` above, so Shape / Radius / Softness / Edge Only / Grid all
		// apply exactly as in the other modes.
		tileRGB = matrixHead ? mix( TileColor.rgb, vec3( 1.0 ), 0.65 ) : TileColor.rgb;
	}

	// ---- Grid ----
	// Distance to the nearest cell border, back in composition pixels so Grid
	// Size reads as a pixel width. The grid is the scaffolding: it stays
	// visible on unlit cells, which is what makes the wall read as a matrix of
	// pixels rather than a handful of floating blobs.
	float gridD    = min( min( inTile.x, 1.0 - inTile.x ),
	                      min( inTile.y, 1.0 - inTile.y ) ) * tsz;
	float gridMask = ( GridSizePx > 0.0 )
	                   ? 1.0 - smoothstep( GridSizePx * 0.5 - 0.5, GridSizePx * 0.5 + 0.5, gridD )
	                   : 0.0;

	// ---- Composite ----
	// anim.x is the sequence gate. With Sequence = "All Slices" it is 1.0 for
	// every slice, which is what makes this behave as a plain Tiler until you
	// actually pick a sequence.
	float tileA = mask * life * edgeKeep * anim.x * TileColor.a;
	float gridA = gridMask * anim.x * GridColor.a;
	// Grid over tile where they overlap, so a grid line is never washed out by
	// a bright tile underneath it.
	tileA *= 1.0 - gridA;

	// Interior = what's inside the slice minus what we drew. Only with Show
	// Original on: with it off the plugin outputs the tiles alone, which is
	// what makes them usable as a mask.
	float interiorA   = ShowOriginal * clamp( srcA - tileA - gridA, 0.0, 1.0 );
	vec3  interiorRGB = srcRGB;

	fragColor = vec4( tileRGB * tileA + GridColor.rgb * gridA + interiorRGB * interiorA,
	                  tileA + gridA + interiorA );
}
