#include "OutlinerPlugin.h"
#include "SharedClock.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace ffglex;

namespace
{
// Flat, group-free parameter list in panel order -- no SetParamGroup calls
// anywhere, on purpose. Groups render in Resolume as collapsed sections you
// have to click open before you can see anything, which the user asked to get
// rid of in Chaser; the real product's Outliner panel is one flat list too.
// Project comes FIRST: you pick the wall, then everything else about how it
// plays. Panel order IS parameter order in FFGL, so that shifts every index
// after it -- an instance in an older composition comes back one slot out of
// place and needs setting once. The user's call, over appending Project to the
// bottom of the panel where it doesn't belong.
// View comes right after it, for the same reason and at the same price: which
// part of the wall is the next thing you pick, and inserting it at 1 shifted
// every later index by one more (accepted by the user, as with Project).
constexpr unsigned int PT_PROJECT  = 0;
constexpr unsigned int PT_VIEW     = 1;
constexpr unsigned int PT_PATTERN  = 2;
constexpr unsigned int PT_SEQUENCE = 3;
constexpr unsigned int PT_STEP     = 4;
constexpr unsigned int PT_ECHOES   = 5;
constexpr unsigned int PT_SUSTAIN  = 6;
constexpr unsigned int PT_RELEASE  = 7;

// Mode (Pixel / Filled) sits right before Width, the control it reinterprets,
// with Fill right after it: inserting both at 8 shifted every later index by
// two (accepted by the user, same trade as Project and View -- an Outliner in
// an older composition comes back with everything from Width on two slots out
// of place and needs setting once).
constexpr unsigned int PT_MODE          = 8;
constexpr unsigned int PT_WIDTH         = 9;
constexpr unsigned int PT_FILL          = 10;
constexpr unsigned int PT_COLOR_H       = 11;// +1 S, +2 B, +3 A
constexpr unsigned int PT_FEATHER       = 15;
constexpr unsigned int PT_GLOW          = 16;
constexpr unsigned int PT_SECOND_EDGE   = 17;
constexpr unsigned int PT_INNER_H       = 18;// +1 S, +2 B, +3 A
constexpr unsigned int PT_INNER_OPACITY = 22;

constexpr unsigned int PT_ANIMATE        = 23;
constexpr unsigned int PT_PHASE          = 24;
constexpr unsigned int PT_ANIM_SPEED     = 25;
constexpr unsigned int PT_FAN            = 26;
constexpr unsigned int PT_RANDOMISE      = 27;
constexpr unsigned int PT_LENGTH         = 28;
constexpr unsigned int PT_COUNT          = 29;
constexpr unsigned int PT_ODD_EVEN       = 30;
constexpr unsigned int PT_FLIP_DIRECTION = 31;

constexpr unsigned int PT_SHOW_ORIGINAL = 32;

constexpr unsigned int PT_EFFECT_TYPE   = 33;
constexpr unsigned int PT_SYMMETRY      = 34;
constexpr unsigned int PT_EFFECT1_H     = 35;// +1 S, +2 B, +3 A
constexpr unsigned int PT_EFFECT2_H     = 39;// +1 S, +2 B, +3 A
constexpr unsigned int PT_EFFECT_CYCLES = 43;
constexpr unsigned int PT_EFFECT_SPEED  = 44;

// Mode values. Pixel = the stroke is Width pixels wide on every slice, exactly
// what Outliner always did. Filled = the stroke is Fill x the slice's own inset
// (see SliceInset), so one slider fills every slice to the same FRACTION of
// the way to its centre whatever its size -- at Fill 1 the whole slice.
constexpr int kModePixel  = 0;
constexpr int kModeFilled = 1;

constexpr float kEchoesMin = 0.0f;
// FF_TYPE_STANDARD slider, fractional, range 0-8 -- see Chaser's ChaserPlugin.cpp
// for why (FF_TYPE_INTEGER draws as an un-draggable -/+ stepper in Resolume).
constexpr float kEchoesMax = 8.0f;

constexpr float kWidthMinPx   = 0.0f;
constexpr float kWidthMaxPx   = 64.0f;
// Capped at the same 64 px as Width. It used to run to 256 px, which on a
// 10 px stroke washes the outline out completely long before the slider is
// half way -- all the usable travel was crammed into the first couple of
// percent, reported as "prevelik range".
constexpr float kFeatherMinPx = 0.0f;
constexpr float kFeatherMaxPx = 64.0f;

constexpr float kCountMin = 1.0f;
constexpr float kCountMax = 8.0f;

// Speed is a FREE-RUNNING rate in loops per second, read off SharedClock --
// it is NOT a multiplier on Phase. As a multiplier it did nothing at all
// unless Phase was animated, and any non-integer value made the animation
// visibly jump every time the host's timeline looped back to zero, because
// Phase*Speed wrapped to a fraction instead of a whole loop. A clock that
// never resets cannot do that. See Outliner/CLAUDE.md.
constexpr float kAnimSpeedMin = 0.0f;
constexpr float kAnimSpeedMax = 4.0f;

constexpr float kEffectCyclesMin = 1.0f;
constexpr float kEffectCyclesMax = 16.0f;
constexpr float kEffectSpeedMin  = 0.0f;
constexpr float kEffectSpeedMax  = 4.0f;

// How many slices one instance draws: the width of the SliceData texture
// (one column per slice). Was 256, sized against the user's ~80-slice wall;
// raised to 1024 for big pixel-mapped walls (Phase C, same cap as Chaser).
// The texture is 1024 x 5 RGBA32F = 80 KB, and OpenGL 4.1 core guarantees
// GL_MAX_TEXTURE_SIZE >= 16384 (the M3 Pro reports 16384); InitGL still checks
// and logs it. Anything past the cap is dropped -- and logged, see
// ProcessOpenGL: a silent cut reads as "these slices are broken".
constexpr size_t kMaxSlices = 1024;

// Rows of the SliceData texture -- see shaders/outliner.frag for the layout.
constexpr GLsizei kSliceDataRows = 5;

// A slice whose centre is within this many pixels of the wall's centre X
// counts as "exactly in the center" and gets the documented mirrored
// treatment (both directions drawn) rather than an arbitrary left/right pick.
constexpr float kCentreEpsPx = 1.0f;

int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}

// Floored modulo (always in [0, m)), unlike fmod/% which can go negative.
double FloorMod( double a, double m )
{
	if( m <= 0.0 )
		return 0.0;
	double r = std::fmod( a, m );
	return r < 0.0 ? r + m : r;
}
int FloorModInt( int a, int m )
{
	if( m <= 0 )
		return 0;
	int r = a % m;
	return r < 0 ? r + m : r;
}

// Randomise offsets each slice's animation by a fixed pseudo-random amount.
// Deliberately a DETERMINISTIC hash of the slice index, not a real RNG: the
// same composition reopened later, and every instance of this plugin, must
// produce the identical scatter or a saved look doesn't come back. (The
// Random plugin has the opposite requirement and correctly uses a real
// mt19937 -- these are not the same case, don't unify them.)
float StableHash01( int i )
{
	uint32_t x = static_cast< uint32_t >( i ) * 2654435761u + 1013904223u;
	x ^= x >> 16;
	x *= 2246822519u;
	x ^= x >> 13;
	x *= 3266489917u;
	x ^= x >> 16;
	return static_cast< float >( x ) / 4294967296.0f;
}

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (OUTLINER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Outliner.bundle/Contents/MacOS/Outliner -> .../Outliner.bundle/Contents/Resources).
std::string ShaderDir()
{
#ifdef P6_SHADERS_IN_BUNDLE
	Dl_info info{};
	if( dladdr( reinterpret_cast< const void* >( &ShaderDir ), &info ) == 0 || info.dli_fname == nullptr )
		return std::string();
	const std::string binary   = info.dli_fname;
	const size_t      macosDir = binary.rfind( "/MacOS/" );
	if( macosDir == std::string::npos )
		return std::string();
	return binary.substr( 0, macosDir ) + "/Resources";
#else
	return OUTLINER_SHADER_DIR;
#endif
}

// Shader sources load from disk at InitGL for a fast dev loop. InitGL runs
// once per instance load, so a shader edit still needs the effect removed and
// re-added in Resolume.
std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "Outliner: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// "Is slice X lit in step N", against the step as a hash set built once per
// sequence reparse (OutlinerPlugin::RebuildStepSets). The per-frame gate loop
// asks it up to slices x (Echoes window) times a frame; against the plain name
// list that was a linear string scan, and at 1024 slices with a 16-step
// sequence lighting half the wall and Echoes 8 it was most of the plugin's
// 4 ms of CPU per frame. Same fix as Chaser's StepContains.
bool IsSliceActiveInStep( const std::vector< std::unordered_set< std::string > >& stepSets, int step, const std::string& sliceName )
{
	if( step < 0 || step >= static_cast< int >( stepSets.size() ) )
		return false;
	return stepSets[ static_cast< size_t >( step ) ].count( sliceName ) != 0;
}

// Shoelace formula on the real (possibly rotated) quad -- never the bbox,
// same rule as everywhere else this repo does point-in-slice work. Used to
// order the SliceData columns so a smaller slice nested inside a bigger one
// (e.g. three concentric squares) is checked -- and wins -- before the bigger
// one in outliner.frag's first-match-wins loop. Copied from Chaser.
float QuadArea( const SliceInfo& s )
{
	const float xs[ 4 ] = { s.x0, s.x1, s.x2, s.x3 };
	const float ys[ 4 ] = { s.y0, s.y1, s.y2, s.y3 };
	float       sum      = 0.0f;
	for( int i = 0; i < 4; ++i )
	{
		const int next = ( i + 1 ) % 4;
		sum += xs[ i ] * ys[ next ] - xs[ next ] * ys[ i ];
	}
	return std::fabs( sum ) * 0.5f;
}

// The slice's INSET: the largest distance from its boundary that any point
// inside it reaches, i.e. the radius of the biggest circle that fits in the
// quad. It is what "the centre" means for Filled mode: the shader's d is
// exactly min() of the 4 edge-line distances, so a stroke Inset pixels wide
// covers every pixel of the slice and Fill * Inset stops the same fraction of
// the way in on a 40 px strip and on a 900 px panel alike. Not half the
// shorter bbox side -- on a rotated slice that is wrong, and on a trapezoid
// there is no "shorter side".
//
// Exact, by linear programming in closed form: maximise r subject to
// n_i . p + c_i >= r for the 4 inward edge normals. The optimum sits where 3
// of the constraints are tight, so try all 4 triples, solve each 3x3 system,
// keep the feasible ones and take the largest r. A rectangle's optimum is a
// whole segment of centres (two parallel pairs), which the triple through one
// parallel pair finds just the same. Computed once per reparse, not per frame.
float SliceInset( const SliceInfo& s )
{
	const double xs[ 4 ] = { s.x0, s.x1, s.x2, s.x3 };
	const double ys[ 4 ] = { s.y0, s.y1, s.y2, s.y3 };
	double       area2  = 0.0;
	for( int i = 0; i < 4; ++i )
		area2 += xs[ i ] * ys[ ( i + 1 ) % 4 ] - xs[ ( i + 1 ) % 4 ] * ys[ i ];
	if( std::fabs( area2 ) < 1e-9 )
		return 0.0f;
	const double orient = area2 > 0.0 ? 1.0 : -1.0;

	// Inward unit normal n and offset c of each edge line: n . p + c is the
	// signed distance of p from the line, positive inside.
	double nx[ 4 ], ny[ 4 ], c[ 4 ];
	bool   valid[ 4 ];
	for( int i = 0; i < 4; ++i )
	{
		const int    j   = ( i + 1 ) % 4;
		const double ex  = xs[ j ] - xs[ i ], ey = ys[ j ] - ys[ i ];
		const double len = std::sqrt( ex * ex + ey * ey );
		valid[ i ]       = len > 1e-9;
		nx[ i ]          = valid[ i ] ? orient * -ey / len : 0.0;
		ny[ i ]          = valid[ i ] ? orient * ex / len : 0.0;
		c[ i ]           = -( nx[ i ] * xs[ i ] + ny[ i ] * ys[ i ] );
	}

	double best = 0.0;
	for( int skip = 0; skip < 4; ++skip )
	{
		int t[ 3 ], k = 0;
		for( int i = 0; i < 4; ++i )
			if( i != skip )
				t[ k++ ] = i;
		if( !valid[ t[ 0 ] ] || !valid[ t[ 1 ] ] || !valid[ t[ 2 ] ] )
			continue;
		// Rows (nx, ny, -1) . (px, py, r) = -c, by Cramer's rule.
		auto det3 = []( double a, double b, double cc, double d, double e, double f, double g, double h, double i ) {
			return a * ( e * i - f * h ) - b * ( d * i - f * g ) + cc * ( d * h - e * g );
		};
		const double a0 = nx[ t[ 0 ] ], b0 = ny[ t[ 0 ] ], r0 = -c[ t[ 0 ] ];
		const double a1 = nx[ t[ 1 ] ], b1 = ny[ t[ 1 ] ], r1 = -c[ t[ 1 ] ];
		const double a2 = nx[ t[ 2 ] ], b2 = ny[ t[ 2 ] ], r2 = -c[ t[ 2 ] ];
		const double det = det3( a0, b0, -1.0, a1, b1, -1.0, a2, b2, -1.0 );
		if( std::fabs( det ) < 1e-12 )
			continue;
		const double px = det3( r0, b0, -1.0, r1, b1, -1.0, r2, b2, -1.0 ) / det;
		const double py = det3( a0, r0, -1.0, a1, r1, -1.0, a2, r2, -1.0 ) / det;
		const double r  = det3( a0, b0, r0, a1, b1, r1, a2, b2, r2 ) / det;
		if( r <= best )
			continue;
		// Feasible only if the fourth line is at least r away too.
		if( valid[ skip ] && nx[ skip ] * px + ny[ skip ] * py + c[ skip ] < r - 1e-6 * ( 1.0 + r ) )
			continue;
		best = r;
	}
	return static_cast< float >( best );
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< OutlinerPlugin >,
	"OTLN",                                                                                  // Plugin unique ID (max 4 chars)
	"Planet 6 Outline",                                                                              // Plugin name (16 chars max, FFGL PluginInfoStruct)
	2,                                                                                       // API major version
	1,                                                                                       // API minor version
	1,                                                                                       // Plugin major version
	0,                                                                                       // Plugin minor version
	FF_EFFECT,                                                                               // Plugin type
	"Outlines your Advanced Output slices, with animated lines running around each perimeter",// Description
	"github.com/gregorkunc/resolume_plugin"                                                  // About
);

// A parameter with SetParamRange speaks REAL units with the host in both
// directions: Resolume shows the declared default, sends that same number to
// SetFloatParameter and expects GetFloatParameter to hand it back -- it does
// NOT send 0..1. Proven on the user's own saved compositions: Outliner's
// Echoes is stored as e.g. 1.18 (a normalised value never exceeds 1), and
// Count/Effect Cycles are stored as value 1 against a declared default of 0 --
// the old Normalize( 1, 1, 8 ) = 0 default, clamped up to the range's 1 by the
// host and then Denormalize'd, so a freshly added Outliner started with Count
// 8 and Effect Cycles 16. Same pattern as Chaser's and ColorGrade's
// AddRangedParam; see the root CLAUDE.md.
void OutlinerPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
{
	SetParamInfo( index, name, FF_TYPE_STANDARD, defaultValue );

	// CFFGLPluginManager::SetParamInfo clamps a FF_TYPE_STANDARD default into
	// 0..1; writing defaultFloatVal afterwards is the SDK's own workaround.
	if( defaultValue < 0.0f || defaultValue > 1.0f )
	{
		ParamInfo* info = FindParamInfo( index );
		if( info != nullptr )
			info->defaultFloatVal = defaultValue;
	}

	SetParamRange( index, lo, hi );
}

OutlinerPlugin::OutlinerPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// Which editor project this instance reads. Entry 0 is always
	// "Active (editor)" = ChaserSequences.json, i.e. whichever project the
	// editor has open -- the behaviour every instance had before projects
	// were selectable, so an untouched dropdown changes nothing.
	// Repopulated at runtime from the files actually on disk.
	SetParamInfo( PT_PROJECT, "Project", FF_TYPE_OPTION, static_cast< float >( projectIndex ) );
	SetParamElements( PT_PROJECT, { "Active (editor)" }, { 0.0f }, false );
	// Skrit od 2026-12-08, kot pri Hybrid Constructs: vsaka instanca igra
	// projekt, ki je odprt v urejevalniku (ChaserSequences.json). Parameter
	// ostane na svojem indeksu, da se v shranjenih kompozicijah noben
	// kasnejsi parameter ne premakne; shranjena vrednost se prezre.
	SetParamVisibility( PT_PROJECT, false, false );

	// Which part of the wall this instance outlines. Entry 0 is always "All"
	// = every slice minus hiddenSlices, exactly what every instance did before
	// views existed, so an untouched dropdown changes nothing. Entries 1..N
	// are the custom views the editor writes into the sequence file, rebuilt
	// at runtime and pinned by name like Sequence.
	SetParamInfo( PT_VIEW, "View", FF_TYPE_OPTION, static_cast< float >( viewIndex ) );
	SetParamElements( PT_VIEW, { "All" }, { 0.0f }, false );

	// -- Sequence gating, same two-dropdown split as Chaser --
	SetParamInfo( PT_PATTERN, "Pattern", FF_TYPE_OPTION, static_cast< float >( patternIndex ) );
	SetParamElements( PT_PATTERN, { "Off" }, { 0.0f }, false );

	SetParamInfo( PT_SEQUENCE, "Sequence", FF_TYPE_OPTION, static_cast< float >( sequenceIndex ) );
	SetParamElements( PT_SEQUENCE, { "All Slices" }, { 0.0f }, false );

	SetParamInfo( PT_STEP, "Step", FF_TYPE_STANDARD, step );

	AddRangedParam( PT_ECHOES, "Echoes", echoes, kEchoesMin, kEchoesMax );

	SetParamInfo( PT_SUSTAIN, "Sustain", FF_TYPE_STANDARD, sustain );
	SetParamInfo( PT_RELEASE, "Release", FF_TYPE_STANDARD, release );

	// -- Outline look --
	// Pixel = a stroke Width pixels wide on every slice (what Outliner always
	// did). Filled = a stroke that grows inward by Fill, measured per slice, so
	// Fill 1 fills every slice right to its centre whatever its size -- one
	// slider for a wall mixing 40 px strips and 900 px panels, which Width
	// can't do (any Width that fills the strips is a thin ring on the panels).
	SetParamInfo( PT_MODE, "Mode", FF_TYPE_OPTION, static_cast< float >( fillMode ) );
	SetParamElements( PT_MODE, { "Pixel", "Filled" }, { static_cast< float >( kModePixel ), static_cast< float >( kModeFilled ) }, false );

	AddRangedParam( PT_WIDTH, "Width", widthPx, kWidthMinPx, kWidthMaxPx );

	// A fraction of the slice's own inset, 0..1 -- declared with
	// AddRangedParam like every other ranged param so the host's real value is
	// what is stored and handed back.
	AddRangedParam( PT_FILL, "Fill", fill, 0.0f, 1.0f );
	// Only one of Width / Fill does anything in a given mode, and a live slider
	// that changes nothing reads as broken -- so the other one is hidden.
	UpdateWidthFillVisibility( false );

	RegisterColorParam( PT_COLOR_H, "Color", outlineColor );

	AddRangedParam( PT_FEATHER, "Feather", featherPx, kFeatherMinPx, kFeatherMaxPx );

	SetParamInfo( PT_GLOW, "Glow", FF_TYPE_STANDARD, glow );
	SetParamInfo( PT_SECOND_EDGE, "2nd Edge", FF_TYPE_BOOLEAN, secondEdge ? 1.0f : 0.0f );

	RegisterColorParam( PT_INNER_H, "Inner Color", innerColor );
	SetParamInfo( PT_INNER_OPACITY, "Inner Opacity", FF_TYPE_STANDARD, innerOpacity );

	// -- Animate block --
	SetParamInfo( PT_ANIMATE, "Animate", FF_TYPE_BOOLEAN, animate ? 1.0f : 0.0f );
	SetParamInfo( PT_PHASE, "Phase", FF_TYPE_STANDARD, phase );

	AddRangedParam( PT_ANIM_SPEED, "Speed", animSpeed, kAnimSpeedMin, kAnimSpeedMax );

	SetParamInfo( PT_FAN, "Fan", FF_TYPE_STANDARD, fan );
	SetParamInfo( PT_RANDOMISE, "Randomise", FF_TYPE_STANDARD, randomise );
	SetParamInfo( PT_LENGTH, "Length", FF_TYPE_STANDARD, lineLength );

	// A slider, not FF_TYPE_INTEGER: Resolume draws an integer param as a -/+
	// stepper you cannot drag, which the user already rejected for Echoes.
	// Rounded to a whole line count in ProcessOpenGL.
	AddRangedParam( PT_COUNT, "Count", lineCount, kCountMin, kCountMax );

	SetParamInfo( PT_ODD_EVEN, "Odd/Even", FF_TYPE_BOOLEAN, oddEven ? 1.0f : 0.0f );
	SetParamInfo( PT_FLIP_DIRECTION, "Flip Direction", FF_TYPE_BOOLEAN, flipDirection ? 1.0f : 0.0f );

	SetParamInfo( PT_SHOW_ORIGINAL, "Show Original", FF_TYPE_BOOLEAN, showOriginal ? 1.0f : 0.0f );

	// -- Effect block, ported from SliceEdge --
	SetParamInfo( PT_EFFECT_TYPE, "Effect", FF_TYPE_OPTION, static_cast< float >( effectType ) );
	SetParamElements( PT_EFFECT_TYPE, { "None", "Rotating Rays", "Side To Side", "Up & Down", "Chaser", "Rainbow" }, { 0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f }, false );

	SetParamInfo( PT_SYMMETRY, "Symmetry", FF_TYPE_BOOLEAN, symmetry ? 1.0f : 0.0f );

	RegisterColorParam( PT_EFFECT1_H, "Effect Color 1", effectColor1 );
	RegisterColorParam( PT_EFFECT2_H, "Effect Color 2", effectColor2 );

	// A slider for the same reason as Count, and rounded the same way before it
	// reaches the shader -- see ProcessOpenGL for why it must be whole.
	AddRangedParam( PT_EFFECT_CYCLES, "Effect Cycles", effectCycles, kEffectCyclesMin, kEffectCyclesMax );

	AddRangedParam( PT_EFFECT_SPEED, "Effect Speed", effectSpeed, kEffectSpeedMin, kEffectSpeedMax );

	// Load BOTH files now, at construction, rather than waiting for the first
	// ProcessOpenGL call -- Resolume only calls ProcessOpenGL while the effect
	// is actually rendering, so loading there meant the plugin knew about zero
	// slices from the moment it was added until something rendered, which
	// reads as "the plugin does nothing at all." Must come after the
	// SetParamInfo/SetParamElements calls above, which the dropdown rebuild
	// depends on.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Outliner: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );

	status.Begin( "Outliner", instanceId );
}

OutlinerPlugin::~OutlinerPlugin()
{
	// Paired with the creation log above: an instance created and destroyed in
	// the same instant never reached InitGL, which is what the SDK does when a
	// parameter setter returns FF_FAIL.
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Outliner: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// Width does something only in Pixel mode and Fill only in Filled mode, so the
// idle one is hidden (the same rule Chaser follows for Sustain/Release under an
// envelope). SetParamVisibility only flags a pending host event -- no GL, no
// host call (FFGLPluginManager.cpp) -- so it is safe from inside a setter,
// including the default push instantiateGL makes before InitGL, and it raises
// nothing when the state didn't change.
void OutlinerPlugin::UpdateWidthFillVisibility( bool raiseEvent )
{
	const bool filled = fillMode == kModeFilled;
	SetParamVisibility( PT_WIDTH, !filled, raiseEvent );
	SetParamVisibility( PT_FILL, filled, raiseEvent );
}

// cachedStepSets[ i ][ k ] = step k of cachedSequences[ i ] as a hash set.
// Rebuilt on every reparse (and on the clear when the file goes away), so it
// can never index a sequence list it wasn't built from.
void OutlinerPlugin::RebuildStepSets()
{
	cachedStepSets.clear();
	cachedStepSets.reserve( cachedSequences.size() );
	for( const ChaserSequence& sequence : cachedSequences )
	{
		std::vector< std::unordered_set< std::string > > steps;
		steps.reserve( sequence.steps.size() );
		for( const std::vector< std::string >& names : sequence.steps )
			steps.emplace_back( names.begin(), names.end() );
		cachedStepSets.push_back( std::move( steps ) );
	}
}

void OutlinerPlugin::RegisterColorParam( unsigned int baseIndex, const char* label, const HSBAColor& defaultValue )
{
	// Resolume only renders its native single-swatch color picker for four
	// consecutive Hue/Saturation/Brightness/Alpha params -- see ColorParam.h.
	std::string hue = std::string( label ) + " Hue";
	std::string sat = std::string( label ) + " Saturation";
	std::string bri = std::string( label ) + " Brightness";
	std::string alp = std::string( label ) + " Alpha";

	SetParamInfo( baseIndex + 0, hue.c_str(), FF_TYPE_HUE, defaultValue.h );
	SetParamInfo( baseIndex + 1, sat.c_str(), FF_TYPE_SATURATION, defaultValue.s );
	SetParamInfo( baseIndex + 2, bri.c_str(), FF_TYPE_BRIGHTNESS, defaultValue.b );
	SetParamInfo( baseIndex + 3, alp.c_str(), FF_TYPE_ALPHA, defaultValue.a );
}

std::string OutlinerPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

// Not static any more: which file this instance reads depends on the Project
// dropdown. The reload below already reparses whenever the resolved path
// changes, so switching project takes effect within a frame.
std::string OutlinerPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void OutlinerPlugin::ReloadScreensetupIfChanged()
{
	const std::string resolvedPath = ResolveScreensetupPath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	// When AdvancedOutput.xml is only a `presetFile` pointer, editing the
	// setup in Arena rewrites the *preset* and leaves the pointer alone -- so
	// watching the pointer's mtime alone would never notice a change.
	bool geometryChanged = false;
	if( !lastGeometryPath.empty() && lastGeometryPath != resolvedPath )
	{
		std::error_code geomEc;
		auto            geomMTime = std::filesystem::last_write_time( lastGeometryPath, geomEc );
		geometryChanged           = geomEc || geomMTime != lastGeometryMTime;
	}

	// Manjkajoč preset: največ enkrat na sekundo preveri, ali je medtem
	// nastal (npr. shranjen v Areni), ker se kazalec sam morda ne spremeni.
	bool presetAppeared = false;
	if( !missingPresetPaths.empty() )
	{
		const auto now = std::chrono::steady_clock::now();
		if( now >= nextMissingPresetCheck )
		{
			nextMissingPresetCheck = now + std::chrono::seconds( 1 );
			for( size_t i = 0; i < missingPresetPaths.size() && i < missingPresetMTimes.size(); ++i )
			{
				std::error_code mtimeEc;
				auto            mtime = std::filesystem::last_write_time( missingPresetPaths[ i ], mtimeEc );
				if( mtimeEc )
					mtime = std::filesystem::file_time_type::min();
				if( mtime != missingPresetMTimes[ i ] )
					presetAppeared = true;
			}
		}
	}

	const bool needsReparse = ( resolvedPath != lastResolvedXmlPath ) || geometryChanged || presetAppeared ||
	                          ( fileReadable && ( !lastXmlReadable || currentMTime != lastXmlMTime ) );

	if( fileReadable && needsReparse )
	{
		float             compWidth = 0.0f, compHeight = 0.0f;
		std::string       geometryPath;
		// Mtime znanih poti preseta PRED branjem: parser jih med branjem sam
		// preizkusi, zato bi posnetek po branju zgrešil preset, ki je nastal
		// ali bil dopisan vmes (in ostalo bi 0 rezin).
		std::vector< std::filesystem::file_time_type > preParseMTimes;
		for( const std::string& candidate : missingPresetPaths )
		{
			std::error_code mtimeEc;
			auto            mtime = std::filesystem::last_write_time( candidate, mtimeEc );
			preParseMTimes.push_back( mtimeEc ? std::filesystem::file_time_type::min() : mtime );
		}
		MissingPresetInfo missingPreset;
		const bool        parsed = ParseScreenSetupXml( resolvedPath, allSlicesFromFile, compWidth, compHeight, &geometryPath, &missingPreset );
		if( !parsed )
			allSlicesFromFile.clear();
		lastXmlMTime = currentMTime;
		RebuildSliceGeometryCache();

		lastGeometryPath = geometryPath;
		std::error_code geomEc;
		lastGeometryMTime = std::filesystem::last_write_time( lastGeometryPath, geomEc );

		// Razlog namesto dvoumnega števila: "loaded 0 slice(s)" je bil enak
		// za veljavno prazno steno, pokvarjen XML in manjkajoč preset.
		// Obnašanje ostane isto (0 rezin -> klip gre skozi), le v logu se loči.
		if( !parsed )
		{
			FFGLLog::LogToHost( ( "Outliner: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Outliner: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
			                      ") not found (or not valid XML) in " + dirs + " -- 0 slices, the clip passes through" )
			                        .c_str() );
		}
		// Shrani mtime izpred branja. Če poti prej niso bile znane (prvo branje
		// ali drug preset), min() kot "ni ga bilo": ko se datoteka pojavi, se
		// naslednje preverjanje zagotovo enkrat ponovno prebere.
		if( missingPreset.triedPaths == missingPresetPaths )
			missingPresetMTimes = preParseMTimes;
		else
			missingPresetMTimes.assign( missingPreset.triedPaths.size(), std::filesystem::file_time_type::min() );
		missingPresetPaths = missingPreset.triedPaths;

		std::string msg = "Outliner: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath;
		if( compWidth > 0.0f && compHeight > 0.0f )
			msg += " (XML composition " + std::to_string( static_cast< int >( compWidth ) ) + "x" + std::to_string( static_cast< int >( compHeight ) ) + ")";
		FFGLLog::LogToHost( msg.c_str() );

		// Every slice, not just the count. The repo's own debugging rule
		// (see ../CLAUDE.md) is to compare these lines against Arena and look
		// for a Y mirror BEFORE suspecting sequences or the parser -- that
		// rule exists because a mirrored shader cost Chaser a full round of
		// work aimed at the wrong layer. Logged only on an actual reparse, so
		// it costs nothing per frame.
		for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		{
			const SliceInfo& s = allSlicesFromFile[ i ];
			char             line[ 320 ];
			std::snprintf( line, sizeof( line ),
			               "Outliner:   slice[%zu] '%s' centre(%.0f,%.0f) quad(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)",
			               i, s.sliceName.c_str(),
			               ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f,
			               ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f,
			               s.x0, s.y0, s.x1, s.y1, s.x2, s.y2, s.x3, s.y3 );
			FFGLLog::LogToHost( line );
		}
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		// The !xmlCheckedOnce half matters: without it, a file that was never
		// readable logs absolutely nothing, making a bad path indistinguishable
		// from "loaded fine, just empty."
		allSlicesFromFile.clear();
		RebuildSliceGeometryCache();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "Outliner: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

// Per-slice constants that depend only on the geometry, parallel to
// allSlicesFromFile: computed once per XML reparse instead of every frame (the
// inset is four 3x3 solves, the area was being recomputed twice per
// comparison inside the column sort).
void OutlinerPlugin::RebuildSliceGeometryCache()
{
	sliceAreaFromFile.resize( allSlicesFromFile.size() );
	sliceInsetFromFile.resize( allSlicesFromFile.size() );
	for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
	{
		sliceAreaFromFile[ i ]  = QuadArea( allSlicesFromFile[ i ] );
		sliceInsetFromFile[ i ] = SliceInset( allSlicesFromFile[ i ] );
	}
}

void OutlinerPlugin::ReloadSequenceFileIfChanged()
{
	const std::string resolvedPath = ResolveSequenceFilePath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	const bool needsReparse = ( resolvedPath != lastResolvedSequencePath ) ||
	                          ( fileReadable && ( !lastSequenceReadable || currentMTime != lastSequenceMTime ) );

	if( fileReadable && needsReparse )
	{
		const bool parsed = ParseSequenceFile( resolvedPath, cachedSequences, hiddenSliceNames, &cachedViews, &cachedEnvelopes );
		if( !parsed )
		{
			cachedSequences.clear();
			hiddenSliceNames.clear();
			cachedViews.clear();
			cachedEnvelopes.clear();
		}
		lastSequenceMTime = currentMTime;
		RebuildStepSets();
		// Per-slice directions live in the same file but are parsed by their own
		// copy of Wiper's DirectionsParser, so SequenceFileParser stays
		// byte-identical to Chaser's. Same mtime gate, same moment: an edit in
		// the editor changes sequences and directions in one frame. A missing
		// key, a broken file or an "auto" entry all leave the slice on auto.
		sliceDirections.clear();
		std::vector< SliceDirection > parsedDirections;
		const bool directionsParsed = ParseDirectionsFile( resolvedPath, parsedDirections );
		for( const SliceDirection& d : parsedDirections )
		{
			if( d.outliner != OutlinerDirection::Auto )
				sliceDirections.emplace( d.slice, d.outliner );
		}
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 sequence(s)" oz. "0 slice direction(s)").
		// Obnašanje ostane isto: All Slices, vse smeri na auto.
		if( parsed )
			FFGLLog::LogToHost( ( "Outliner: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s), " +
			                      std::to_string( cachedViews.size() ) + " view(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s)" +
			                      ( directionsParsed ? ", " + std::to_string( sliceDirections.size() ) + " slice direction(s)"
			                                         : std::string() ) +
			                      " from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "Outliner: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences, views or hidden list, playing All Slices" )
			                        .c_str() );
		if( !directionsParsed )
			FFGLLog::LogToHost( ( "Outliner: slice directions PARSE FAILED: " + resolvedPath +
			                      " -- every slice on auto direction" )
			                        .c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateViewDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		cachedSequences.clear();
		hiddenSliceNames.clear();
		cachedViews.clear();
		cachedEnvelopes.clear();
		sliceDirections.clear();
		RebuildStepSets();
		FFGLLog::LogToHost( ( "Outliner: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateViewDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

void OutlinerPlugin::UpdateSequenceDropdownIfChanged()
{
	// One file, two dropdowns -- same split as Chaser, by the "generated" flag
	// the editor writes rather than by name, so renaming a pattern can't break
	// it.
	std::vector< std::string > userNames;
	std::vector< std::string > patternNames;
	userSequenceIndices.clear();
	patternSequenceIndices.clear();

	for( size_t i = 0; i < cachedSequences.size(); ++i )
	{
		if( cachedSequences[ i ].generated )
		{
			patternNames.push_back( cachedSequences[ i ].name );
			patternSequenceIndices.push_back( i );
		}
		else
		{
			userNames.push_back( cachedSequences[ i ].name );
			userSequenceIndices.push_back( i );
		}
	}

	// Taken BEFORE the permanent first entries go in. A list holding only "All
	// Slices" / "Off" is what a missing, half-written or unparseable file looks
	// like as well as a genuinely empty project. Neither case may overwrite the
	// remembered selection, or one bad read would permanently reset
	// Sequence/Pattern to the first entry even after the file comes back.
	const bool haveUserSequences = !userNames.empty();
	const bool havePatterns      = !patternNames.empty();

	// THE difference from Chaser. Chaser's Sequence list is only sequences, and
	// no selection means nothing lights up. An outliner with no sequence must
	// outline EVERYTHING (the real product's "View: All"), so entry 0 is a
	// permanent "All Slices" that means "no gating at all" and userSequence
	// indices are offset by one from here on.
	userNames.insert( userNames.begin(), "All Slices" );

	// "Off" is always first in Pattern and always means "use Sequence
	// instead", so the two dropdowns never fight over which one is playing.
	patternNames.insert( patternNames.begin(), "Off" );

	// raiseEvent=true so Resolume refreshes the option list immediately.
	if( userNames != lastDropdownNames )
	{
		std::vector< float > values( userNames.size() );
		for( size_t i = 0; i < userNames.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_SEQUENCE, userNames, values, true );
		lastDropdownNames = userNames;

		// Keep the selection pinned by NAME across a rebuild, not by raw index,
		// so reordering sequences in the editor doesn't silently swap which one
		// is playing.
		int newIndex = 0;
		for( size_t i = 0; i < userNames.size(); ++i )
		{
			if( userNames[ i ] == lastSelectedSequenceName )
			{
				newIndex = static_cast< int >( i );
				break;
			}
		}
		sequenceIndex = newIndex;
		if( haveUserSequences )
			lastSelectedSequenceName = userNames[ static_cast< size_t >( newIndex ) ];
	}

	if( patternNames != lastPatternDropdownNames )
	{
		std::vector< float > values( patternNames.size() );
		for( size_t i = 0; i < patternNames.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_PATTERN, patternNames, values, true );
		lastPatternDropdownNames = patternNames;

		int newIndex = 0;
		for( size_t i = 0; i < patternNames.size(); ++i )
		{
			if( patternNames[ i ] == lastSelectedPatternName )
			{
				newIndex = static_cast< int >( i );
				break;
			}
		}
		patternIndex = newIndex;
		if( havePatterns )
			lastSelectedPatternName = patternNames[ static_cast< size_t >( newIndex ) ];
	}
}

void OutlinerPlugin::UpdateViewDropdownIfChanged()
{
	std::vector< std::string > viewNames;
	for( const ChaserView& view : cachedViews )
		viewNames.push_back( view.name );

	// Taken BEFORE "All" goes in, same rule as Sequence/Pattern: a list holding
	// only "All" is also what a missing, half-written or unparseable file looks
	// like, and that must never overwrite the remembered view -- one bad read
	// would otherwise drop the instance back to the whole wall for good.
	const bool haveViews = !viewNames.empty();

	std::vector< std::string > labels = viewNames;
	labels.insert( labels.begin(), "All" );
	if( labels == lastViewDropdownNames )
		return;

	std::vector< float > values( labels.size() );
	for( size_t i = 0; i < labels.size(); ++i )
		values[ i ] = static_cast< float >( i );
	// raiseEvent=true so Resolume refreshes the option list immediately.
	SetParamElements( PT_VIEW, labels, values, true );
	lastViewDropdownNames = labels;

	// Pinned by NAME across a rebuild: reordering or adding views in the editor
	// must not silently swap which part of the wall this instance draws. The
	// search skips entry 0 -- "All" is selectedViewName == "", never a label.
	int newIndex = 0;
	if( !selectedViewName.empty() )
	{
		auto hit = std::find( viewNames.begin(), viewNames.end(), selectedViewName );
		if( hit != viewNames.end() )
			newIndex = static_cast< int >( std::distance( viewNames.begin(), hit ) ) + 1;
		else if( haveViews )
			FFGLLog::LogToHost( ( "Outliner: view '" + selectedViewName + "' is gone, falling back to All" ).c_str() );
	}
	viewIndex = newIndex;
	if( haveViews )
		selectedViewName = newIndex > 0 ? viewNames[ static_cast< size_t >( newIndex - 1 ) ] : std::string();
}

FFResult OutlinerPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "outliner.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "outliner.frag" );

	// Logged unconditionally (once per instance load, so it costs nothing).
	// Without it an InitGL failure is completely invisible: Resolume just
	// silently never calls ProcessOpenGL, and quad.Initialise() in particular
	// reports nothing at all on failure.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Outliner: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Outliner: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Outliner: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// One RGBA32F texture, one column per slice and kSliceDataRows rows tall,
	// holding all slice geometry, the sequence gate, the per-slice animation
	// offsets and the Filled-mode inset (see shaders/outliner.frag for the
	// layout). NEAREST filtering and texelFetch mean no interpolation ever
	// touches these values.
	//
	// Normally kMaxSlices wide. GL 4.1 core guarantees GL_MAX_TEXTURE_SIZE >=
	// 16384, so the clamp below never bites on real hardware -- it is there so a
	// driver that reports less degrades to fewer slices (logged) instead of a
	// texture that silently fails to allocate and draws nothing.
	GLint maxTextureSize = 0;
	glGetIntegerv( GL_MAX_TEXTURE_SIZE, &maxTextureSize );
	sliceCapacity = std::min( kMaxSlices, static_cast< size_t >( std::max( maxTextureSize, 1 ) ) );
	{
		char buf[ 160 ];
		std::snprintf( buf, sizeof( buf ), "Outliner: GL_MAX_TEXTURE_SIZE %d -> slice cap %zu%s", maxTextureSize, sliceCapacity,
		               sliceCapacity < kMaxSlices ? " (BELOW the built-in 1024)" : "" );
		FFGLLog::LogToHost( buf );
	}
	glGenTextures( 1, &sliceDataTexture );
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( sliceCapacity ), kSliceDataRows, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );// hand the context back in its default state

	FFGLLog::LogToHost( "Outliner: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult OutlinerPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Outliner: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	// Both reloads run before the input-texture check on purpose: keeping the
	// plugin's view of these files live must not depend on there being a frame
	// to draw.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& inputTexture = *pGL->inputTextures[ 0 ];

	// The per-slice geometry cache is rebuilt by every path that changes the
	// slice list; this only makes a cache that ever fell out of step rebuild
	// itself instead of being indexed past its end. One size compare a frame.
	if( sliceAreaFromFile.size() != allSlicesFromFile.size() )
		RebuildSliceGeometryCache();

	// ---- Which slices: the "All" set, and the View actually drawn ----
	// allViewSlices is "All": every slice in file order minus the ones hidden
	// in the Sequence Editor -- exactly the list this plugin drew before views
	// existed, and still the REFERENCE for everything per-slice below. Hidden
	// slices are dropped entirely: never outlined, and excluded from the
	// shader's hit test too, so an overlapping slice underneath a hidden one
	// becomes reachable.
	//
	// The hidden list is looked up through a hash set built here, not with a
	// linear find per slice -- at 1024 slices against a long hidden list the
	// find alone was a measurable slice of the frame. string_view keys point
	// into hiddenSliceNames, which nothing modifies during this frame.
	// allKeyOfFile[ f ] = position in allViewSlices of allSlicesFromFile[ f ],
	// or -1 when it isn't in "All" (hidden, or past the cap) -- the view path
	// below used to find that with a linear search per slice, i.e. O(N^2).
	const std::unordered_set< std::string_view > hidden( hiddenSliceNames.begin(), hiddenSliceNames.end() );
	std::vector< const SliceInfo* >              allViewSlices;
	std::vector< int >                           allKeyOfFile( allSlicesFromFile.size(), -1 );
	allViewSlices.reserve( allSlicesFromFile.size() );
	for( size_t f = 0; f < allSlicesFromFile.size(); ++f )
	{
		if( hidden.count( allSlicesFromFile[ f ].sliceName ) == 0 )
		{
			allKeyOfFile[ f ] = static_cast< int >( allViewSlices.size() );
			allViewSlices.push_back( &allSlicesFromFile[ f ] );
		}
	}
	// Past the texture's width the rest are dropped, in file order as before
	// -- but no longer silently: a slice missing from the wall with nothing in
	// the log looks exactly like a parser bug. Logged once per distinct count,
	// not once per frame.
	if( allViewSlices.size() > sliceCapacity )
	{
		if( lastTruncatedFrom != allViewSlices.size() )
		{
			lastTruncatedFrom = allViewSlices.size();
			FFGLLog::LogToHost( ( "Outliner: " + std::to_string( allViewSlices.size() ) + " visible slices, only the first " +
			                      std::to_string( sliceCapacity ) + " (file order) are drawn -- the rest are dropped" )
			                        .c_str() );
		}
		for( size_t f = 0; f < allKeyOfFile.size(); ++f )
			if( allKeyOfFile[ f ] >= static_cast< int >( sliceCapacity ) )
				allKeyOfFile[ f ] = -1;
		allViewSlices.resize( sliceCapacity );
	}
	else
	{
		lastTruncatedFrom = 0;
	}

	// A custom View narrows that to the slices it lists -- and those are the
	// ONLY ones outlined and the only ones in the hit test, so a slice that
	// sits under another one in the full wall becomes reachable in a view that
	// leaves the top one out. A view is an explicit list, so it is NOT
	// filtered by hiddenSlices: hiding the big full-stage slice in "All" and
	// giving it a view of its own is a legitimate setup. Order stays file
	// order whatever order the view lists them in.
	const ChaserView* chosenView = nullptr;
	if( viewIndex > 0 && static_cast< size_t >( viewIndex - 1 ) < cachedViews.size() )
		chosenView = &cachedViews[ static_cast< size_t >( viewIndex - 1 ) ];

	// visibleSlices = what is drawn; sliceKeys[i] = the per-slice key of
	// visibleSlices[i]. The key is the slice's position in allViewSlices, so in
	// "All" it is exactly the old index i and every look is unchanged, and a
	// slice keeps the SAME key -- the same Randomise scatter, Odd/Even
	// direction -- in every view it appears in. A slice that is only in a view
	// (hidden in "All") gets a key past the end of "All", by file order among
	// the hidden ones, so it is just as stable.
	std::vector< const SliceInfo* > visibleSlices;
	std::vector< int >              sliceKeys;
	if( !chosenView )
	{
		visibleSlices = allViewSlices;
		for( size_t k = 0; k < visibleSlices.size(); ++k )
			sliceKeys.push_back( static_cast< int >( k ) );
	}
	else
	{
		const std::unordered_set< std::string_view > inViewNames( chosenView->slices.begin(), chosenView->slices.end() );
		int                                          hiddenRank = 0;
		size_t                                       inViewTotal = 0;
		for( size_t f = 0; f < allSlicesFromFile.size(); ++f )
		{
			const SliceInfo& s      = allSlicesFromFile[ f ];
			const bool       inView = inViewNames.count( s.sliceName ) != 0;
			const int        key    = allKeyOfFile[ f ] >= 0 ? allKeyOfFile[ f ]
			                                                 : static_cast< int >( allViewSlices.size() ) + hiddenRank++;
			if( !inView )
				continue;
			++inViewTotal;
			if( visibleSlices.size() < sliceCapacity )
			{
				visibleSlices.push_back( &s );
				sliceKeys.push_back( key );
			}
		}
		if( inViewTotal > sliceCapacity )
		{
			if( lastViewTruncatedFrom != inViewTotal )
			{
				lastViewTruncatedFrom = inViewTotal;
				FFGLLog::LogToHost( ( "Outliner: view '" + chosenView->name + "' has " + std::to_string( inViewTotal ) +
				                      " slices, only the first " + std::to_string( sliceCapacity ) + " (file order) are drawn" )
				                        .c_str() );
			}
		}
		else
		{
			lastViewTruncatedFrom = 0;
		}
	}

	// Index of visibleSlices[ i ] in allSlicesFromFile, for the per-slice
	// geometry constants cached on reparse (area, inset).
	auto fileIndexOf = [ this ]( const SliceInfo* s ) { return static_cast< size_t >( s - allSlicesFromFile.data() ); };

	const int totalSlots = static_cast< int >( visibleSlices.size() );

	// "All", rezine so naložene, a so vse skrite ("Hide all"): nobena obroba,
	// kot pri praznem Viewu. Prej je to šlo v shaderjev "nič naloženo"
	// passthrough, torej je "skrij vse" pokazal cel klip. Spodaj se zato
	// naloži isti stolpec z obrnjenim okvirjem kot za prazen View. Prehod v
	// log enkrat.
	const bool allSlicesHidden = !chosenView && totalSlots == 0 && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Outliner: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; no outline is drawn" )
		                              .c_str()
		                        : ( chosenView ? "Outliner: view '" + chosenView->name + "' selected (left All with every slice hidden); " +
		                                             std::to_string( totalSlots ) + " slice(s) in it"
		                                       : allSlicesFromFile.empty() ? std::string( "Outliner: no slices loaded any more (were all hidden); the clip passes through" )
		                                                                   : std::string( "Outliner: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}
	const bool drawNothing = totalSlots == 0 && ( chosenView || allSlicesHidden );

	{
		const std::string viewSummary = ( chosenView ? "'" + chosenView->name + "'" : std::string( "All" ) ) + " -> " +
		                                std::to_string( totalSlots ) + " of " + std::to_string( allSlicesFromFile.size() ) + " slice(s)";
		if( viewSummary != lastLoggedViewSummary )
		{
			// Once per change, not per frame. A view whose names don't match the
			// screen setup shows up here as fewer slices than it lists.
			lastLoggedViewSummary = viewSummary;
			FFGLLog::LogToHost( ( "Outliner: view " + viewSummary +
			                      ( chosenView ? " (view lists " + std::to_string( chosenView->slices.size() ) + ")" : std::string() ) )
			                        .c_str() );
		}
	}

	// ---- Resolve the selected sequence ----
	// Pattern wins whenever it isn't Off. Sequence index 0 is "All Slices",
	// which resolves to no sequence at all -- and that means gate 1.0, not 0.0.
	const ChaserSequence* chosen = nullptr;
	if( patternIndex > 0 && static_cast< size_t >( patternIndex - 1 ) < patternSequenceIndices.size() )
	{
		chosen = &cachedSequences[ patternSequenceIndices[ static_cast< size_t >( patternIndex - 1 ) ] ];
	}
	else if( sequenceIndex > 0 && static_cast< size_t >( sequenceIndex - 1 ) < userSequenceIndices.size() )
	{
		chosen = &cachedSequences[ userSequenceIndices[ static_cast< size_t >( sequenceIndex - 1 ) ] ];
	}
	const int effectiveStepCount = chosen ? std::max( 1, static_cast< int >( chosen->steps.size() ) ) : 1;
	// The chosen sequence's steps as hash sets (parallel to cachedSequences,
	// see RebuildStepSets). Same steps, so the same answers as the name lists.
	static const std::vector< std::unordered_set< std::string > > kNoSteps;
	const size_t chosenSlot = chosen ? static_cast< size_t >( chosen - cachedSequences.data() ) : 0;
	const std::vector< std::unordered_set< std::string > >& chosenSets =
	    ( chosen && chosenSlot < cachedStepSets.size() ) ? cachedStepSets[ chosenSlot ] : kNoSteps;

	// ---- Step position: driven entirely by the Step param, which the user
	// animates with Resolume's own BPM Sync/Timeline/FFT. No internal clock. ----
	const double stepValue = FloorMod( static_cast< double >( step ) * effectiveStepCount, static_cast< double >( effectiveStepCount ) );
	const int    stepFloor = static_cast< int >( std::floor( stepValue ) );
	const float  stepFrac  = static_cast< float >( stepValue - stepFloor );

	const float holdSteps      = std::max( 0.0f, echoes );
	const int   windowLength   = std::min( static_cast< int >( std::ceil( holdSteps ) ) + 1, effectiveStepCount );
	const float clampedSustain = std::min( std::max( sustain, 0.0f ), 1.0f );
	const float clampedRelease = std::max( clampedSustain, std::min( std::max( release, 0.0f ), 1.0f ) );

	// The Sequence Editor's monitor, at most once a second. Dropdown labels
	// exactly as Resolume shows them; no "envelope", nothing here plays one.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "view", StatusWriter::Pick( lastViewDropdownNames, viewIndex ) );
		status.Add( "sequence", StatusWriter::Pick( lastDropdownNames, sequenceIndex ) );
		status.Add( "pattern", StatusWriter::Pick( lastPatternDropdownNames, patternIndex ) );
		status.Add( "step", static_cast< double >( step ) );
		status.Add( "stepIndex", chosen ? stepFloor : 0 );
		status.Add( "stepCount", chosen ? effectiveStepCount : 0 );
		status.Add( "slices", totalSlots );
		// Samo ko velja: monitor tako loči "0 rezin, ker so vse skrite" od
		// "0 rezin, nič naloženo".
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Commit();
	}

	// ---- Per-slice gate, and the per-slice animation constants the shader
	// would otherwise have to recompute for every pixel ----
	// The wall's centre is the MEAN of the visible slice centres, not the
	// bounding box centre, so one outlying slice can't drag "the middle"
	// somewhere the eye doesn't agree with. Measured over "All", not over the
	// view: direction (left/right of centre) and Fan are then the same for a
	// slice in every view, like its key. Only when "All" is empty (everything
	// hidden, a view showing some of it) does the drawn set stand in.
	const std::vector< const SliceInfo* >& centreSlices = allViewSlices.empty() ? visibleSlices : allViewSlices;
	const int                              centreCount  = static_cast< int >( centreSlices.size() );
	float                                  wallCentreX = 0.0f, wallCentreY = 0.0f;
	for( int i = 0; i < centreCount; ++i )
	{
		const SliceInfo& s = *centreSlices[ static_cast< size_t >( i ) ];
		wallCentreX += ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f;
		wallCentreY += ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f;
	}
	if( centreCount > 0 )
	{
		wallCentreX /= static_cast< float >( centreCount );
		wallCentreY /= static_cast< float >( centreCount );
	}

	float maxDistFromCentre = 1.0f;
	for( int i = 0; i < centreCount; ++i )
	{
		const SliceInfo& s  = *centreSlices[ static_cast< size_t >( i ) ];
		const float      cx = ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f;
		const float      cy = ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f;
		maxDistFromCentre   = std::max( maxDistFromCentre, std::hypot( cx - wallCentreX, cy - wallCentreY ) );
	}

	std::vector< float > sliceGate( static_cast< size_t >( totalSlots ), 1.0f );
	std::vector< float > sliceDir( static_cast< size_t >( totalSlots ), 1.0f );
	std::vector< float > sliceFan( static_cast< size_t >( totalSlots ), 0.0f );
	std::vector< float > sliceRand( static_cast< size_t >( totalSlots ), 0.0f );

	for( int i = 0; i < totalSlots; ++i )
	{
		const SliceInfo&   s         = *visibleSlices[ static_cast< size_t >( i ) ];
		const std::string& sliceName = s.sliceName;
		// The stable per-slice key (see above): i itself in "All".
		const int key = sliceKeys[ static_cast< size_t >( i ) ];

		// -- Sequence gate. No sequence selected ("All Slices") means every
		// slice is fully on: that is what a plain Outliner does, and it is the
		// opposite of Chaser's default, deliberately. --
		float gate = 1.0f;
		if( chosen )
		{
			gate = 0.0f;
			for( int k = 0; k < windowLength; ++k )
			{
				const int stepToCheck = FloorModInt( stepFloor - k, effectiveStepCount );
				if( !IsSliceActiveInStep( chosenSets, stepToCheck, sliceName ) )
					continue;

				// How long ago this hit fired, measured in steps. Echoes HOLDS
				// it fully visible for that many extra steps, and only then does
				// Sustain/Release fade it over one final step -- same semantics
				// as Chaser, where stretching the whole envelope instead was
				// reported as "Echoes 1 looks like no echo whatsoever."
				const float ageSteps = static_cast< float >( k ) + stepFrac;
				if( ageSteps < holdSteps )
				{
					gate = 1.0f;
				}
				else
				{
					const float t = ageSteps - holdSteps;
					if( t < clampedSustain )
						gate = 1.0f;
					else if( t < clampedRelease )
						gate = 1.0f - ( t - clampedSustain ) / std::max( clampedRelease - clampedSustain, 1e-5f );
					else
						gate = 0.0f;
				}
				break;// most recent matching hit wins
			}
		}
		sliceGate[ static_cast< size_t >( i ) ] = gate;

		// -- Travel direction, per the documented rule: "slices to the right of
		// the center will always animate clockwise, slices to the left of the
		// center will animate counter clockwise and slices exactly in the
		// center will be mirrored." dir == 0 encodes "mirrored"; the shader
		// draws both directions and takes the brighter. --
		const float cx = ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f;
		const float cy = ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f;
		const float dx = cx - wallCentreX;

		float dir = ( std::fabs( dx ) < kCentreEpsPx ) ? 0.0f : ( dx > 0.0f ? 1.0f : -1.0f );
		// A per-slice "directions" entry replaces only that BASE direction, in
		// the same encoding (+1 clockwise on screen, -1 counter-clockwise, 0
		// mirrored), so Flip and Odd/Even below apply on top exactly as they do
		// to Auto: each one negates, i.e. they combine as XOR -- cw + Flip runs
		// ccw, cw + Flip + an odd key runs cw again. A mirrored slice already
		// runs both ways and negating 0 leaves it mirrored, which is also what
		// Auto's centred slice has always done under Flip. Absent / "auto" ->
		// not in the map -> the rule above, untouched.
		if( !sliceDirections.empty() )
		{
			const auto found = sliceDirections.find( sliceName );
			if( found != sliceDirections.end() )
			{
				switch( found->second )
				{
				case OutlinerDirection::CW: dir = 1.0f; break;
				case OutlinerDirection::CCW: dir = -1.0f; break;
				case OutlinerDirection::Mirrored: dir = 0.0f; break;
				case OutlinerDirection::Auto: break;
				}
			}
		}
		if( flipDirection )
			dir = -dir;
		if( oddEven && ( key & 1 ) )
			dir = -dir;
		sliceDir[ static_cast< size_t >( i ) ] = dir;

		// Fan offsets each slice's animation "from the center outward", so the
		// offset has to grow with distance from the wall's centre.
		sliceFan[ static_cast< size_t >( i ) ]  = std::hypot( cx - wallCentreX, cy - wallCentreY ) / maxDistFromCentre;
		// A view-only slice can sit further out than any slice of "All";
		// capped so its Fan offset stays within the same 0..1 as everyone's.
		sliceFan[ static_cast< size_t >( i ) ]  = std::min( sliceFan[ static_cast< size_t >( i ) ], 1.0f );
		sliceRand[ static_cast< size_t >( i ) ] = StableHash01( key );
	}

	// ---- Column order: smallest quad first ----
	// outliner.frag's per-pixel test is first-match-wins, so a slice nested
	// inside a bigger one (e.g. three concentric squares) is only reachable if
	// its column comes first; in file order, whichever of the two sat first in
	// Resolume's XML won every pixel of the overlap. Only the COLUMN order is
	// permuted, never visibleSlices itself: everything above is keyed on the
	// file-order key (Randomise's StableHash01( key ), Odd/Even's key & 1 --
	// in "All" key == i), so sorting the slices would quietly change how every
	// saved composition looks. The shader reads nothing but the hit column's own texels, so it
	// doesn't care which column a slice lands in. stable_sort keeps equal-area
	// slices in file order, i.e. exactly as before for non-nested walls.
	std::vector< int > columnOrder( static_cast< size_t >( totalSlots ) );
	for( int i = 0; i < totalSlots; ++i )
		columnOrder[ static_cast< size_t >( i ) ] = i;
	// Areas come from the reparse cache (the same QuadArea values the sort used
	// to recompute twice per comparison), so the order is unchanged.
	std::vector< float > sliceArea( static_cast< size_t >( totalSlots ) );
	for( int i = 0; i < totalSlots; ++i )
		sliceArea[ static_cast< size_t >( i ) ] = sliceAreaFromFile[ fileIndexOf( visibleSlices[ static_cast< size_t >( i ) ] ) ];
	std::stable_sort( columnOrder.begin(), columnOrder.end(),
	                  [ &sliceArea ]( int a, int b ) { return sliceArea[ static_cast< size_t >( a ) ] < sliceArea[ static_cast< size_t >( b ) ]; } );

	// ---- Upload slice data into the RGBA32F texture and draw ----
	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	if( totalSlots > 0 )
	{
		std::vector< float > rowVerts01( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowVerts23( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowAnim( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowBounds( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowFill( static_cast< size_t >( totalSlots ) * 4, 0.0f );
		for( int column = 0; column < totalSlots; ++column )
		{
			// Column `column` holds slice i; every per-slice value is still
			// looked up by i.
			const int        i = columnOrder[ static_cast< size_t >( column ) ];
			const SliceInfo& s = *visibleSlices[ static_cast< size_t >( i ) ];
			const size_t     o = static_cast< size_t >( column ) * 4;

			rowVerts01[ o + 0 ] = s.x0;
			rowVerts01[ o + 1 ] = s.y0;
			rowVerts01[ o + 2 ] = s.x1;
			rowVerts01[ o + 3 ] = s.y1;

			rowVerts23[ o + 0 ] = s.x2;
			rowVerts23[ o + 1 ] = s.y2;
			rowVerts23[ o + 2 ] = s.x3;
			rowVerts23[ o + 3 ] = s.y3;

			rowAnim[ o + 0 ] = sliceGate[ static_cast< size_t >( i ) ];
			rowAnim[ o + 1 ] = sliceDir[ static_cast< size_t >( i ) ];
			rowAnim[ o + 2 ] = sliceFan[ static_cast< size_t >( i ) ];
			rowAnim[ o + 3 ] = sliceRand[ static_cast< size_t >( i ) ];

			// The parser already keeps a bounding box of the 4 vertices. It must
			// never be used as the hit test (rotated slices), but it is a very
			// cheap reject: 4 compares instead of 4 cross products, for every
			// slice the pixel isn't anywhere near -- which is nearly all of them
			// on an 80-slice wall.
			rowBounds[ o + 0 ] = s.minX;
			rowBounds[ o + 1 ] = s.minY;
			rowBounds[ o + 2 ] = s.maxX;
			rowBounds[ o + 3 ] = s.maxY;

			// The slice's inset (largest distance from its boundary, see
			// SliceInset), which Filled mode scales by Fill. A per-slice
			// constant, so it is solved once per reparse, not per pixel.
			rowFill[ o + 0 ] = sliceInsetFromFile[ fileIndexOf( &s ) ];
		}

		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts01.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts23.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowAnim.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 3, totalSlots, 1, GL_RGBA, GL_FLOAT, rowBounds.data() );
		sliceGrid.Update( SliceGrid::Reject::BoundingBox, rowVerts01.data(), rowVerts23.data(), rowBounds.data(), totalSlots,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 4, totalSlots, 1, GL_RGBA, GL_FLOAT, rowFill.data() );
		glActiveTexture( GL_TEXTURE0 );
	}
	else if( drawNothing )
	{
		// (Isto velja za "All" z vsemi rezinami skritimi, glej drawNothing.)
		// A custom view that matches no slice (empty, or names that aren't in
		// this screen setup) must draw NOTHING. With SliceCount 0 the shader
		// deliberately passes the whole clip through -- the right failure mode
		// when no slices loaded at all, and exactly the wrong one here: picking
		// an empty view mid-show would flash the full clip onto the wall. One
		// column whose bounding box is inside-out (min > max) is rejected by
		// the shader's box test for every pixel, so every pixel takes the
		// ordinary "outside every slice" path and Show Original still applies.
		const float nothing[ 4 ]  = { 0.0f, 0.0f, 0.0f, 0.0f };
		const float noBounds[ 4 ] = { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 3, 1, 1, GL_RGBA, GL_FLOAT, noBounds );
		sliceGrid.Update( SliceGrid::Reject::BoundingBox, nothing, nothing, noBounds, 1,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 4, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glActiveTexture( GL_TEXTURE0 );
	}
	else
	{
		// Nic nalozeno (SliceCount 0, passthrough): prazna mreza.
		sliceGrid.Update( SliceGrid::Reject::BoundingBox, nullptr, nullptr, nullptr, 0,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
	}

	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding  textureBinding( inputTexture.Handle );

	shader.Set( "InputTexture", 0 );
	shader.Set( "SliceData", 1 );
	FFGLTexCoords maxUV = GetMaxGLTexCoords( inputTexture );
	shader.Set( "MaxUV", maxUV.s, maxUV.t );
	shader.Set( "CanvasSizePx", static_cast< float >( currentViewport.width ), static_cast< float >( currentViewport.height ) );
	shader.Set( "SliceCount", drawNothing ? 1 : totalSlots );

	shader.Set( "WidthPx", widthPx );
	shader.Set( "FillMode", fillMode == kModeFilled ? 1.0f : 0.0f );
	shader.Set( "Fill", std::min( std::max( fill, 0.0f ), 1.0f ) );
	shader.Set( "FeatherPx", featherPx );
	shader.Set( "Glow", glow );
	shader.Set( "SecondEdge", secondEdge ? 1.0f : 0.0f );

	float colorR, colorG, colorB;
	HSVtoRGB( outlineColor.h, outlineColor.s, outlineColor.b, colorR, colorG, colorB );
	shader.Set( "OutlineColor", colorR, colorG, colorB, outlineColor.a );

	float innerR, innerG, innerB;
	HSVtoRGB( innerColor.h, innerColor.s, innerColor.b, innerR, innerG, innerB );
	shader.Set( "InnerColor", innerR, innerG, innerB, innerColor.a );
	shader.Set( "InnerOpacity", innerOpacity );

	shader.Set( "Animate", animate ? 1.0f : 0.0f );
	// Two independent ways to move the line, added together, and BOTH are
	// seamless at the loop point:
	//   * Phase  -- animate it with the host (timeline / BPM Sync / FFT). One
	//     full sweep of 0..1 is exactly one trip around the perimeter, so when
	//     the timeline snaps back to 0 the fract() in the shader lands on the
	//     identical value. This only holds because Speed no longer scales it.
	//   * Speed  -- a free-running rate in loops per second off the shared
	//     clock, which never resets and so can never jump. Phase can stay
	//     static, or be used as an offset on top.
	shader.Set( "Phase", phase + static_cast< float >( std::fmod( GetSharedClockSeconds() * animSpeed, 1.0 ) ) );
	shader.Set( "Fan", fan );
	shader.Set( "Randomise", randomise );
	shader.Set( "LineLength", lineLength );
	// Count is a slider now, but lineMask() in the shader loops over a whole
	// number of evenly spaced lines, so a fractional count means nothing there.
	shader.Set( "LineCount", std::max( 1, RoundToInt( lineCount ) ) );
	shader.Set( "ShowOriginal", showOriginal ? 1.0f : 0.0f );

	shader.Set( "EffectType", effectType );
	shader.Set( "Symmetry", symmetry ? 1.0f : 0.0f );

	float effect1R, effect1G, effect1B;
	HSVtoRGB( effectColor1.h, effectColor1.s, effectColor1.b, effect1R, effect1G, effect1B );
	shader.Set( "EffectColor1", effect1R, effect1G, effect1B, effectColor1.a );

	float effect2R, effect2G, effect2B;
	HSVtoRGB( effectColor2.h, effectColor2.s, effectColor2.b, effect2R, effect2G, effect2B );
	shader.Set( "EffectColor2", effect2R, effect2G, effect2B, effectColor2.a );

	// Rounded to a whole number on purpose. Chaser and Rainbow walk
	// tPerim * EffectCycles, and Rotating Rays walks angle * EffectCycles; both
	// coordinates wrap 1 -> 0 somewhere on screen (the slice's v0 corner, the
	// rays' 180-degree line), and only a whole cycle count meets itself there.
	// A fractional slider value would put a hard colour seam at that point.
	shader.Set( "EffectCycles", static_cast< float >( std::max( 1, RoundToInt( effectCycles ) ) ) );
	shader.Set( "EffectSpeed", effectSpeed );
	// Wrapped so the float uniform keeps enough precision over a long VJ set;
	// every effect turns this back into a phase via fract(time * speed).
	shader.Set( "SharedTime", static_cast< float >( std::fmod( GetSharedClockSeconds(), 10000.0 ) ) );

	if( !loggedRenderDiagnostics )
	{
		loggedRenderDiagnostics = true;
		char        buf[ 640 ];
		const bool  haveSlice = totalSlots > 0;
		const auto& s0        = haveSlice ? *visibleSlices[ 0 ] : SliceInfo{};
		std::snprintf( buf, sizeof( buf ),
		               "Outliner: first render -- viewport %ux%u, tex %ux%u (hw %ux%u), maxUV %.3f,%.3f | slices %d, uniformLoc SliceData=%d | view '%s' | sequence '%s' steps %d step=%.3f | wallCentre(%.0f,%.0f) | slice[0] '%s' v0(%.0f,%.0f) v2(%.0f,%.0f) gate %.2f dir %.0f",
		               currentViewport.width, currentViewport.height,
		               inputTexture.Width, inputTexture.Height, inputTexture.HardwareWidth, inputTexture.HardwareHeight,
		               maxUV.s, maxUV.t,
		               totalSlots,
		               shader.FindUniform( "SliceData" ),
		               chosenView ? chosenView->name.c_str() : "All",
		               chosen ? chosen->name.c_str() : "(All Slices)", effectiveStepCount, step,
		               wallCentreX, wallCentreY,
		               haveSlice ? s0.sliceName.c_str() : "-",
		               s0.x0, s0.y0, s0.x2, s0.y2,
		               haveSlice ? sliceGate[ 0 ] : -1.0f,
		               haveSlice ? sliceDir[ 0 ] : 0.0f );
		FFGLLog::LogToHost( buf );
	}

	sliceGrid.Bind( shader.GetGLID() );
	quad.Draw();
	sliceGrid.Unbind();

	// Leave the context as we found it: the slice-data texture is still bound
	// on unit 1 at this point, and the SDK expects the default state back.
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult OutlinerPlugin::DeInitGL()
{
	sliceGrid.DeInitGL();
	shader.FreeGLResources();
	quad.Release();
	if( sliceDataTexture != 0 )
	{
		glDeleteTextures( 1, &sliceDataTexture );
		sliceDataTexture = 0;
	}

	return FF_SUCCESS;
}

FFResult OutlinerPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	switch( dwIndex )
	{
	case PT_PROJECT:
		// Skrit parameter (glej konstruktor): vrednost iz starejse kompozicije,
		// ki je kazala na drug projekt, se namenoma prezre.
		break;
	case PT_VIEW:
		viewIndex = RoundToInt( value );
		// Remember the NAME ("" for All). An index past the end of the current
		// list (a placeholder-only list while the file is unreadable) keeps
		// the remembered name, same as Sequence.
		if( viewIndex == 0 )
			selectedViewName.clear();
		else if( viewIndex > 0 && viewIndex < static_cast< int >( lastViewDropdownNames.size() ) )
			selectedViewName = lastViewDropdownNames[ static_cast< size_t >( viewIndex ) ];
		break;
	case PT_PATTERN:
		patternIndex = RoundToInt( value );
		if( patternIndex >= 0 && patternIndex < static_cast< int >( lastPatternDropdownNames.size() ) )
			lastSelectedPatternName = lastPatternDropdownNames[ static_cast< size_t >( patternIndex ) ];
		break;
	case PT_SEQUENCE:
		sequenceIndex = RoundToInt( value );
		if( sequenceIndex >= 0 && sequenceIndex < static_cast< int >( lastDropdownNames.size() ) )
			lastSelectedSequenceName = lastDropdownNames[ static_cast< size_t >( sequenceIndex ) ];
		break;
	case PT_STEP:
		step = value;
		break;
	case PT_ECHOES:
		echoes = std::min( std::max( value, kEchoesMin ), kEchoesMax );
		break;
	case PT_SUSTAIN:
		sustain = value;
		break;
	case PT_RELEASE:
		release = value;
		break;

	case PT_MODE:
		fillMode = RoundToInt( value ) == kModeFilled ? kModeFilled : kModePixel;
		UpdateWidthFillVisibility( true );
		break;
	case PT_WIDTH:
		widthPx = std::min( std::max( value, kWidthMinPx ), kWidthMaxPx );
		break;
	case PT_FILL:
		fill = std::min( std::max( value, 0.0f ), 1.0f );
		break;
	case PT_COLOR_H:
		outlineColor.h = value;
		break;
	case PT_COLOR_H + 1:
		outlineColor.s = value;
		break;
	case PT_COLOR_H + 2:
		outlineColor.b = value;
		break;
	case PT_COLOR_H + 3:
		outlineColor.a = value;
		break;
	case PT_FEATHER:
		featherPx = std::min( std::max( value, kFeatherMinPx ), kFeatherMaxPx );
		break;
	case PT_GLOW:
		glow = value;
		break;
	case PT_SECOND_EDGE:
		secondEdge = value != 0.0f;
		break;
	case PT_INNER_H:
		innerColor.h = value;
		break;
	case PT_INNER_H + 1:
		innerColor.s = value;
		break;
	case PT_INNER_H + 2:
		innerColor.b = value;
		break;
	case PT_INNER_H + 3:
		innerColor.a = value;
		break;
	case PT_INNER_OPACITY:
		innerOpacity = value;
		break;

	case PT_ANIMATE:
		animate = value != 0.0f;
		break;
	case PT_PHASE:
		phase = value;
		break;
	case PT_ANIM_SPEED:
		animSpeed = std::min( std::max( value, kAnimSpeedMin ), kAnimSpeedMax );
		break;
	case PT_FAN:
		fan = value;
		break;
	case PT_RANDOMISE:
		randomise = value;
		break;
	case PT_LENGTH:
		lineLength = value;
		break;
	case PT_COUNT:
		lineCount = std::min( std::max( value, kCountMin ), kCountMax );
		break;
	case PT_ODD_EVEN:
		oddEven = value != 0.0f;
		break;
	case PT_FLIP_DIRECTION:
		flipDirection = value != 0.0f;
		break;

	case PT_SHOW_ORIGINAL:
		showOriginal = value != 0.0f;
		break;

	case PT_EFFECT_TYPE:
		effectType = RoundToInt( value );
		break;
	case PT_SYMMETRY:
		symmetry = value != 0.0f;
		break;
	case PT_EFFECT1_H:
		effectColor1.h = value;
		break;
	case PT_EFFECT1_H + 1:
		effectColor1.s = value;
		break;
	case PT_EFFECT1_H + 2:
		effectColor1.b = value;
		break;
	case PT_EFFECT1_H + 3:
		effectColor1.a = value;
		break;
	case PT_EFFECT2_H:
		effectColor2.h = value;
		break;
	case PT_EFFECT2_H + 1:
		effectColor2.s = value;
		break;
	case PT_EFFECT2_H + 2:
		effectColor2.b = value;
		break;
	case PT_EFFECT2_H + 3:
		effectColor2.a = value;
		break;
	case PT_EFFECT_CYCLES:
		effectCycles = std::min( std::max( value, kEffectCyclesMin ), kEffectCyclesMax );
		break;
	case PT_EFFECT_SPEED:
		effectSpeed = std::min( std::max( value, kEffectSpeedMin ), kEffectSpeedMax );
		break;

	default:
	{
		// NEVER return FF_FAIL for an unknown index. The SDK's instantiateGL
		// pushes every parameter's default into a freshly built instance
		// *before* calling InitGL, and deletes the whole instance the moment
		// any setter returns FF_FAIL -- so a single unexpected index silently
		// means the effect is never initialised and never renders, with nothing
		// logged anywhere. Log and carry on instead.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Outliner: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}

	return FF_SUCCESS;
}

FFResult OutlinerPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	// Outliner has no text parameters, but the host may still address one
	// (e.g. a stale index from a composition saved by an older build). Same
	// reasoning as above: never fail, or the instance gets deleted.
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Outliner: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float OutlinerPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_VIEW:
		return static_cast< float >( viewIndex );
	case PT_PATTERN:
		return static_cast< float >( patternIndex );
	case PT_SEQUENCE:
		return static_cast< float >( sequenceIndex );
	case PT_STEP:
		return step;
	case PT_ECHOES:
		return echoes;
	case PT_SUSTAIN:
		return sustain;
	case PT_RELEASE:
		return release;

	case PT_MODE:
		return static_cast< float >( fillMode );
	case PT_WIDTH:
		return widthPx;
	case PT_FILL:
		return fill;
	case PT_COLOR_H:
		return outlineColor.h;
	case PT_COLOR_H + 1:
		return outlineColor.s;
	case PT_COLOR_H + 2:
		return outlineColor.b;
	case PT_COLOR_H + 3:
		return outlineColor.a;
	case PT_FEATHER:
		return featherPx;
	case PT_GLOW:
		return glow;
	case PT_SECOND_EDGE:
		return secondEdge ? 1.0f : 0.0f;
	case PT_INNER_H:
		return innerColor.h;
	case PT_INNER_H + 1:
		return innerColor.s;
	case PT_INNER_H + 2:
		return innerColor.b;
	case PT_INNER_H + 3:
		return innerColor.a;
	case PT_INNER_OPACITY:
		return innerOpacity;

	case PT_ANIMATE:
		return animate ? 1.0f : 0.0f;
	case PT_PHASE:
		return phase;
	case PT_ANIM_SPEED:
		return animSpeed;
	case PT_FAN:
		return fan;
	case PT_RANDOMISE:
		return randomise;
	case PT_LENGTH:
		return lineLength;
	case PT_COUNT:
		return lineCount;
	case PT_ODD_EVEN:
		return oddEven ? 1.0f : 0.0f;
	case PT_FLIP_DIRECTION:
		return flipDirection ? 1.0f : 0.0f;

	case PT_SHOW_ORIGINAL:
		return showOriginal ? 1.0f : 0.0f;

	case PT_EFFECT_TYPE:
		return static_cast< float >( effectType );
	case PT_SYMMETRY:
		return symmetry ? 1.0f : 0.0f;
	case PT_EFFECT1_H:
		return effectColor1.h;
	case PT_EFFECT1_H + 1:
		return effectColor1.s;
	case PT_EFFECT1_H + 2:
		return effectColor1.b;
	case PT_EFFECT1_H + 3:
		return effectColor1.a;
	case PT_EFFECT2_H:
		return effectColor2.h;
	case PT_EFFECT2_H + 1:
		return effectColor2.s;
	case PT_EFFECT2_H + 2:
		return effectColor2.b;
	case PT_EFFECT2_H + 3:
		return effectColor2.a;
	case PT_EFFECT_CYCLES:
		return effectCycles;
	case PT_EFFECT_SPEED:
		return effectSpeed;
	}

	return 0.0f;
}
