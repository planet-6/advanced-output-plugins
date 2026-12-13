// Outliner: strokes an outline INSIDE every Advanced Output slice, with
// optional tapered lines travelling around each slice's perimeter.
//
// The whole point of this plugin over ../../SliceEdge/ is that the slice
// corners are KNOWN here (parsed from the ScreenSetup XML) instead of having
// to be discovered by ray-marching an alpha channel. That turns three
// separately expensive things into closed-form arithmetic:
//
//   * distance to the slice boundary  -- a convex quad is the intersection of
//     4 half-planes, so for an interior point the distance to the boundary is
//     exactly min() of the 4 point-to-line distances. No marching, no
//     MaxSampleDist cap, and the stroke is pixel-accurate and strictly
//     INSIDE, so it can never bleed onto a neighbouring slice.
//   * the perimeter coordinate the Chaser/Rainbow effects walk -- exact even
//     on rotated, non-rectangular slices (SliceEdge can only approximate it,
//     see its perimeterCoordinate()).
//   * per-slice animation offsets -- precomputed once per frame in C++.
//
// SliceData layout -- width = slice count (up to 1024), height = 5, RGBA32F:
//   row 0: (x0, y0, x1, y1)                    InputRect vertices 0 and 1
//   row 1: (x2, y2, x3, y3)                    InputRect vertices 2 and 3
//   row 2: (gate, dir, fanOffset, randOffset)  resolved in OutlinerPlugin.cpp
//   row 3: (minX, minY, maxX, maxY)            bounding box, cheap reject only
//   row 4: (inset, -, -, -)                    largest boundary distance inside
//                                              the slice (SliceInset), for Filled
// A texture rather than uniform arrays because uniform arrays blew past the
// hardware's 4096 fragment-uniform-component limit and silently refused to
// link -- see ../src/OutlinerPlugin.cpp.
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

uniform float WidthPx;
// Mode: 0 = Pixel (stroke WidthPx wide), 1 = Filled (stroke Fill x the slice's
// own inset, so Fill 1 reaches the centre of every slice whatever its size).
uniform float FillMode;
uniform float Fill;
uniform float FeatherPx;
uniform float Glow;
uniform float SecondEdge;
uniform vec4 OutlineColor;
uniform vec4 InnerColor;
uniform float InnerOpacity;

uniform float Animate;
// Already the SUM of the Phase param and the free-running Speed clock,
// combined in C++ -- see OutlinerPlugin.cpp for why Speed is not a multiplier
// on Phase any more (it made the loop point jump for any non-integer value).
uniform float Phase;
uniform float Fan;
uniform float Randomise;
uniform float LineLength;
uniform int LineCount;
uniform float ShowOriginal;

uniform int EffectType;// 0 = None, 1 = Rotating Rays, 2 = Side To Side, 3 = Up & Down, 4 = Chaser, 5 = Rainbow
uniform float Symmetry;
uniform vec4 EffectColor1;
uniform vec4 EffectColor2;
uniform float EffectCycles;
uniform float EffectSpeed;
uniform float SharedTime;

in vec2 uv;
out vec4 fragColor;

const float TAU = 6.28318530718;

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

float DistToEdgeLine( vec2 p, vec2 a, vec2 e, float len )
{
	return abs( Cross2( e, p - a ) ) / max( len, 1e-5 );
}

// How far along an edge the fragment projects, 0..1.
float ProjectOnEdge( vec2 p, vec2 a, vec2 e )
{
	return clamp( dot( p - a, e ) / max( dot( e, e ), 1e-5 ), 0.0, 1.0 );
}

// -- Effects, ported from ../../SliceEdge/shaders/edge.frag --

float wavePattern( float coordinate01, float cycles, float phaseTime )
{
	return fract( coordinate01 * cycles + phaseTime );
}

// Rotating Rays / Side To Side / Up & Down read the fragment's ABSOLUTE
// composition pixel position, not a coordinate local to this slice, so the
// pattern reads as one continuous sweep crossing every slice on the wall
// regardless of where each slice sits or what shape it is.
vec3 globalPatternColor( vec2 pixelPos )
{
	float coordinate;
	if( EffectType == 1 )// Rotating Rays
	{
		vec2  center = CanvasSizePx * 0.5;
		vec2  rel    = pixelPos - center;
		float angle  = atan( rel.y, rel.x );
		if( Symmetry > 0.5 )
			angle = abs( angle );
		coordinate = angle / TAU + 0.5;
	}
	else if( EffectType == 2 )// Side To Side
	{
		coordinate = pixelPos.x / max( CanvasSizePx.x, 1.0 );
		if( Symmetry > 0.5 )
			coordinate = abs( coordinate - 0.5 ) * 2.0;
	}
	else// Up & Down (3)
	{
		coordinate = pixelPos.y / max( CanvasSizePx.y, 1.0 );
		if( Symmetry > 0.5 )
			coordinate = abs( coordinate - 0.5 ) * 2.0;
	}

	float pattern = wavePattern( coordinate, EffectCycles, SharedTime * EffectSpeed );
	float mixT    = smoothstep( 0.48, 0.52, pattern );
	return mix( EffectColor1.rgb, EffectColor2.rgb, mixT );
}

// A smooth, seamless brightness wave travelling around the perimeter between
// Effect Color 1/2 -- EffectCycles full light/dark gradients fit around the
// loop. Every instance reads the same SharedTime, so they stay phase-locked.
vec3 chaserColor( float tPerim )
{
	float wave = 0.5 + 0.5 * cos( ( tPerim * EffectCycles - SharedTime * EffectSpeed ) * TAU );
	return mix( EffectColor2.rgb, EffectColor1.rgb, wave );
}

vec3 hsv2rgb( float h, float s, float v )
{
	vec3 k = vec3( 1.0, 2.0 / 3.0, 1.0 / 3.0 );
	vec3 p = abs( fract( h + k ) * 6.0 - 3.0 );
	return v * mix( vec3( 1.0 ), clamp( p - 1.0, 0.0, 1.0 ), s );
}

// Ignores Effect Color 1/2 on purpose: this is the continuous-spectrum
// alternative to the two-stop-gradient effects, not a variant of them.
vec3 rainbowColor( float tPerim )
{
	float hue = fract( tPerim * EffectCycles - SharedTime * EffectSpeed );
	return hsv2rgb( hue, 1.0, 1.0 );
}

// The travelling line(s). `tt` runs 0..1 in the direction of travel.
// fract( head - tt ) is 0 exactly at the comet's head and grows BACKWARD
// along the travel direction, so the taper trails the head instead of leading
// it -- swap the operands and the comet visibly flies tail-first.
float lineMask( float tt, float head )
{
	float best = 0.0;
	float len  = max( LineLength, 1e-4 );
	for( int k = 0; k < LineCount; ++k )
	{
		float u = fract( head - tt + float( k ) / float( LineCount ) );
		best    = max( best, 1.0 - smoothstep( 0.0, len, u ) );
	}
	return best;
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
		// Outside every slice there is nothing to outline. Show Original still
		// has to let the clip through, otherwise the effect would double as a
		// slice mask even when the user asked to see the picture.
		fragColor = ( ShowOriginal > 0.5 ) ? srcPremul : vec4( 0.0 );
		return;
	}

	// ---- Everything below runs for the ONE containing slice only ----
	// Keeping it out of the loop above is what makes an 80-slice wall
	// affordable: N cheap rejects plus one exact derivation, not N derivations.
	vec2  e0 = v1 - v0, e1 = v2 - v1, e2 = v3 - v2, e3 = v0 - v3;
	float l0 = length( e0 ), l1 = length( e1 ), l2 = length( e2 ), l3 = length( e3 );

	float d0 = DistToEdgeLine( pixelPos, v0, e0, l0 );
	float d1 = DistToEdgeLine( pixelPos, v1, e1, l1 );
	float d2 = DistToEdgeLine( pixelPos, v2, e2, l2 );
	float d3 = DistToEdgeLine( pixelPos, v3, e3, l3 );
	float d  = min( min( d0, d1 ), min( d2, d3 ) );// exact distance to the boundary, inward

	// Perimeter coordinate: walk to the nearest edge's start, then along it by
	// this fragment's projection. Exact for any convex quad, rotation and all.
	float perim = max( l0 + l1 + l2 + l3, 1e-5 );
	float t;
	if( d == d0 )
		t = ( ProjectOnEdge( pixelPos, v0, e0 ) * l0 ) / perim;
	else if( d == d1 )
		t = ( l0 + ProjectOnEdge( pixelPos, v1, e1 ) * l1 ) / perim;
	else if( d == d2 )
		t = ( l0 + l1 + ProjectOnEdge( pixelPos, v2, e2 ) * l2 ) / perim;
	else
		t = ( l0 + l1 + l2 + ProjectOnEdge( pixelPos, v3, e3 ) * l3 ) / perim;

	// Whether v0->v1->v2->v3 happens to run clockwise on screen depends on the
	// winding Resolume wrote into the XML, which is not guaranteed. Normalise
	// it here so "increasing t" always means clockwise -- otherwise the
	// documented "right of the centre animates clockwise" rule would silently
	// invert on some setups, which is precisely the class of quiet mirroring
	// that already cost Chaser a full round of work.
	// Composition space has y pointing DOWN, so a POSITIVE signed area is
	// clockwise as seen on the output.
	float area2 = Cross2( v1 - v0, v2 - v0 ) + Cross2( v2 - v0, v3 - v0 );
	if( area2 < 0.0 )
		t = 1.0 - t;

	// ---- Stroke ----
	// Glow softens/extends the outer falloff (single-pass approximate bloom:
	// nothing actually bleeds outside the slice, but it reads as a soft glow
	// at typical Width/Glow settings and costs no extra passes).
	float falloff = mix( 1.0, 24.0, clamp( Glow, 0.0, 1.0 ) );
	float w       = max( WidthPx, 0.001 );
	// Filled: the stroke width is measured per slice. The inset is the largest
	// d any pixel of this slice can have (solved exactly in C++), so at Fill 1
	// every pixel has d <= w and band1 is 1 across the whole slice -- filled
	// right to its centre on a 40 px strip and a 900 px panel alike. Only the
	// hit slice's texel is read, after the loop, like everything else here.
	if( FillMode > 0.5 )
		w = max( Fill * texelFetch( SliceData, ivec2( hit, 4 ), 0 ).x, 0.001 );

	// d is measured inward from the boundary, so the stroke is ALWAYS on the
	// inside -- the documented behaviour, and the reason neighbouring slices
	// can never be bled onto. Feather extends the fade further inward.
	float band1 = 1.0 - smoothstep( w, w + FeatherPx + falloff, d );
	// 2nd Edge is a concentric second stroke one gap further in: stroke, gap,
	// stroke, each of width w, so it is centred at d = 2.5w. In Filled mode w
	// scales with the slice, so stroke+gap+stroke only fits inside it while
	// Fill is below about 0.4; above that the second stroke runs past the
	// centre and only the first one is left -- by Fill 1 that one is the whole
	// slice anyway.
	float band2 = SecondEdge * ( 1.0 - smoothstep( w * 0.5 - 1.0, w * 0.5 + falloff, abs( d - 2.5 * w ) ) );

	float stroke = clamp( band1 + band2, 0.0, 1.0 );

	if( Animate > 0.5 )
	{
		// anim.z/anim.w are the per-slice Fan and Randomise offsets, resolved
		// once per frame in C++ (Randomise is a stable hash of the slice index,
		// not a real RNG, so a saved look comes back identical).
		//
		// Fan is halved on purpose. It spreads the slices apart by up to half a
		// loop; a FULL loop of spread wraps straight back onto itself, so the
		// top of a 0..1 Fan slider used to be indistinguishable from the
		// bottom and most of the visible change was crammed into the first few
		// percent. Both Fan and Randomise are STATIC spread controls -- animate
		// either one and it jumps at the loop point, because each slice's
		// offset is a different non-integer fraction of the perimeter. Phase is
		// the thing to animate.
		float head = Phase + Fan * anim.z * 0.5 + Randomise * anim.w;

		float best;
		if( anim.y > 0.5 )
			best = lineMask( t, head );// clockwise
		else if( anim.y < -0.5 )
			best = lineMask( 1.0 - t, head );// counter clockwise
		else
			best = max( lineMask( t, head ), lineMask( 1.0 - t, head ) );// "exactly in the center will be mirrored"

		stroke *= best;
	}

	// ---- Colour ----
	vec3 outlineRGB = OutlineColor.rgb;
	if( EffectType == 1 || EffectType == 2 || EffectType == 3 )
		outlineRGB = globalPatternColor( pixelPos );
	else if( EffectType == 4 )
		outlineRGB = chaserColor( t );
	else if( EffectType == 5 )
		outlineRGB = rainbowColor( t );

	// anim.x is the sequence gate. With Sequence = "All Slices" it is 1.0 for
	// every slice, which is what makes this behave as a plain outliner until
	// you actually pick a sequence.
	float outlineA = stroke * anim.x * OutlineColor.a;

	// Interior = what's inside the slice minus the stroke. Only drawn with
	// Show Original on: with it off the plugin outputs the outlines alone,
	// which is what makes them usable as a mask. Inner Color tints what shows
	// through -- Show Original + Inner Opacity 1 gives solid coloured slices
	// with outlines on top.
	float interiorA   = ShowOriginal * clamp( srcA - stroke, 0.0, 1.0 );
	vec3  interiorRGB = mix( srcRGB, InnerColor.rgb, InnerColor.a * InnerOpacity );

	fragColor = vec4( outlineRGB * outlineA + interiorRGB * interiorA, outlineA + interiorA );
}
