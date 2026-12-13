#include "TilerPlugin.h"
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
#include <unordered_set>
#include <vector>

using namespace ffglex;

namespace
{
// Flat, group-free parameter list in panel order -- no SetParamGroup calls
// anywhere, on purpose. Groups render in Resolume as collapsed sections you
// have to click open before you can see anything, which the user asked to get
// rid of in Chaser. (The real product's Tiler panel does use Pattern/Shape/Grid
// groups; this repo's convention wins, and the ordering below still keeps those
// three blocks together so the panel reads the same top to bottom.)
// Project comes FIRST: you pick the wall, then everything else about how it
// plays. Panel order IS parameter order in FFGL, so that shifts every index
// after it -- an instance in an older composition comes back one slot out of
// place and needs setting once.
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

constexpr unsigned int PT_TILE_SIZE    = 8;
constexpr unsigned int PT_COLOR_SOURCE = 9;
constexpr unsigned int PT_MODE         = 10;

constexpr unsigned int PT_PHASE          = 11;
constexpr unsigned int PT_ANIM_SPEED     = 12;
constexpr unsigned int PT_LENGTH         = 13;
constexpr unsigned int PT_SEED           = 14;
constexpr unsigned int PT_RANDOMISE      = 15;
constexpr unsigned int PT_FAN_COMP       = 16;
constexpr unsigned int PT_MIRROR_SLICE_X = 17;
constexpr unsigned int PT_MIRROR_SLICE_Y = 18;
constexpr unsigned int PT_MIRROR_COMP    = 19;
constexpr unsigned int PT_TILE_H         = 20;// +1 S, +2 B, +3 A

constexpr unsigned int PT_SHAPE     = 24;
constexpr unsigned int PT_RADIUS    = 25;
constexpr unsigned int PT_SOFTNESS  = 26;
constexpr unsigned int PT_EDGE_ONLY = 27;

constexpr unsigned int PT_GRID_SIZE = 28;
constexpr unsigned int PT_GRID_H    = 29;// +1 S, +2 B, +3 A

constexpr unsigned int PT_SHOW_ORIGINAL = 33;

constexpr float kEchoesMin = 0.0f;
// FF_TYPE_STANDARD slider, fractional, range 0-8 -- see Chaser's ChaserPlugin.cpp
// for why (FF_TYPE_INTEGER draws as an un-draggable -/+ stepper in Resolume).
constexpr float kEchoesMax = 8.0f;

// Tile Size is in COMPOSITION pixels, matching the real product's "TileSize
// 80". Not a tile count: a count would make tiles stretch with the slice's
// aspect, and the user already thinks in panel pixels (the Sequence Editor's
// Pixelmap mode takes Panel Size X/Y in pixels too).
//
// The ceiling was 256 for one round and the user asked for smaller tiles. The
// floor was never the problem -- 2 px was always reachable. The SLIDER was: on
// his real 768x1024 slice, 256 px is 3x4 tiles and the whole top 60% of the
// travel does nothing worth looking at, while every fine grid he actually
// wanted was crammed into the bottom tenth (20 px sat at 7% of the slider).
// Halving the ceiling doubles the resolution across the entire control. Same
// lesson as Outliner's Feather: the question is what fraction of the slider
// produces visible change, not what the number says.
//
// 128 px is still 6x8 tiles on his slice -- chunkier than the reference
// screenshot's look -- so nothing usable was given up at the top. The floor
// moved to 1 px so "as small as it goes" really is per-pixel; tile count costs
// the shader nothing (the per-fragment work is O(slices), the tile maths is
// O(1)), so there is no reason to hold it at 2.
constexpr float kTileSizeMin = 1.0f;
constexpr float kTileSizeMax = 128.0f;

// Speed is a FREE-RUNNING rate in cycles per second, read off SharedClock --
// it is NOT a multiplier on Phase. Outliner shipped it as a multiplier once:
// it then did nothing at all unless Phase was animated, and any non-integer
// value made the animation visibly jump every time the host's timeline looped
// back to zero, because Phase*Speed wrapped to a fraction instead of a whole
// cycle. A clock that never resets cannot do that. See Tiler/CLAUDE.md.
constexpr float kAnimSpeedMin = 0.0f;
constexpr float kAnimSpeedMax = 4.0f;

// Grid Size is a stroke width in composition pixels. Capped low on purpose:
// past a handful of pixels the grid stops being a grid and starts being the
// whole picture, and the same "what fraction of the slider does anything
// visible" argument that shrank Outliner's Feather range applies here.
constexpr float kGridSizeMin = 0.0f;
constexpr float kGridSizeMax = 16.0f;

// How many discrete "decks" the Seed slider shuffles through. Seed is
// quantised rather than passed through continuously because the docs describe
// it as switching between a bunch of different looks, not as morphing between
// them -- and a continuous seed fed to a hash produces noise, not looks.
constexpr float kSeedDecks = 1024.0f;

// How many slices one instance draws: the width of the SliceData texture
// (one column per slice). Was 256, sized against the user's ~80-slice wall;
// raised to 1024 for big pixel-mapped walls (Phase C, same cap as Chaser).
// The texture is 1024 x 4 RGBA32F = 64 KB, and OpenGL 4.1 core guarantees
// GL_MAX_TEXTURE_SIZE >= 16384 (the M3 Pro reports 16384); InitGL still checks
// and logs it. Anything past the cap is dropped -- and logged, see
// ProcessOpenGL: a silent cut reads as "these slices are broken".
constexpr size_t kMaxSlices = 1024;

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

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (TILER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Tiler.bundle/Contents/MacOS/Tiler -> .../Tiler.bundle/Contents/Resources).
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
	return TILER_SHADER_DIR;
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
		FFGLLog::LogToHost( ( "Tiler: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// "Is slice X lit in step N", against the step as a hash set built once per
// sequence reparse (TilerPlugin::RebuildStepSets). The per-frame gate loop
// asks it up to slices x (Echoes window) times a frame; against the plain name
// list that was a linear string scan, and at 1024 slices with a 16-step
// sequence lighting half the wall and Echoes 8 it was most of the plugin's
// ~4 ms of CPU per frame. Same fix as Chaser's StepContains.
bool IsSliceActiveInStep( const std::vector< std::unordered_set< std::string > >& stepSets, int step, const std::string& sliceName )
{
	if( step < 0 || step >= static_cast< int >( stepSets.size() ) )
		return false;
	return stepSets[ static_cast< size_t >( step ) ].count( sliceName ) != 0;
}

// Shoelace formula on the real (possibly rotated) quad -- never the bbox,
// same rule as everywhere else this repo does point-in-slice work. Used only
// to order the SliceData texture columns so a smaller slice nested inside a
// bigger one (e.g. three concentric squares) is checked -- and wins -- before
// the bigger one in tiler.frag's first-match-wins loop. Copied from Chaser.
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

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< TilerPlugin >,
	"TILR",                                                           // Plugin unique ID (max 4 chars)
	"Planet 6 Tiler",                                                          // Plugin name (16 chars max, FFGL PluginInfoStruct)
	2,                                                                // API major version
	1,                                                                // API minor version
	1,                                                                // Plugin major version
	0,                                                                // Plugin minor version
	FF_EFFECT,                                                        // Plugin type
	"Animated pixel tile patterns inside your Advanced Output slices",// Description
	"github.com/gregorkunc/resolume_plugin"                           // About
);

// A parameter with SetParamRange speaks REAL units with the host in both
// directions: Resolume shows the declared default, sends that same number to
// SetFloatParameter and expects GetFloatParameter to hand it back -- it does
// NOT send 0..1. Proven on the user's own saved compositions, which store Tile
// Size as value="2" against a default of 0.622 (= the old Normalize(80)): the
// old Normalize/Denormalize pair read that displayed "2" as ~255 px tiles.
// Same pattern as Chaser's and ColorGrade's AddRangedParam; see the root
// CLAUDE.md.
void TilerPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

TilerPlugin::TilerPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// Which editor project this instance reads. Entry 0 is always
	// "Active (editor)" = ChaserSequences.json, i.e. whichever project the
	// editor has open. Repopulated at runtime from the files actually on disk.
	SetParamInfo( PT_PROJECT, "Project", FF_TYPE_OPTION, static_cast< float >( projectIndex ) );
	SetParamElements( PT_PROJECT, { "Active (editor)" }, { 0.0f }, false );
	// Skrit od 2026-12-08, kot pri Hybrid Constructs: vsaka instanca igra
	// projekt, ki je odprt v urejevalniku (ChaserSequences.json). Parameter
	// ostane na svojem indeksu, da se v shranjenih kompozicijah noben
	// kasnejsi parameter ne premakne; shranjena vrednost se prezre.
	SetParamVisibility( PT_PROJECT, false, false );

	// Which part of the wall this instance tiles -- the real product's "View".
	// Entry 0 is always "All" = every slice minus hiddenSlices, exactly what
	// every instance did before views existed, so an untouched dropdown changes
	// nothing. Entries 1..N are the custom views the editor writes into the
	// sequence file, rebuilt at runtime and pinned by name like Sequence.
	SetParamInfo( PT_VIEW, "View", FF_TYPE_OPTION, static_cast< float >( viewIndex ) );
	SetParamElements( PT_VIEW, { "All" }, { 0.0f }, false );

	// -- Sequence gating, same two-dropdown split as Chaser/Outliner. --
	SetParamInfo( PT_PATTERN, "Pattern", FF_TYPE_OPTION, static_cast< float >( patternIndex ) );
	SetParamElements( PT_PATTERN, { "Off" }, { 0.0f }, false );

	SetParamInfo( PT_SEQUENCE, "Sequence", FF_TYPE_OPTION, static_cast< float >( sequenceIndex ) );
	SetParamElements( PT_SEQUENCE, { "All Slices" }, { 0.0f }, false );

	SetParamInfo( PT_STEP, "Step", FF_TYPE_STANDARD, step );

	AddRangedParam( PT_ECHOES, "Echoes", echoes, kEchoesMin, kEchoesMax );

	SetParamInfo( PT_SUSTAIN, "Sustain", FF_TYPE_STANDARD, sustain );
	SetParamInfo( PT_RELEASE, "Release", FF_TYPE_STANDARD, release );

	// -- The tile grid itself --
	// A STANDARD slider, not FF_TYPE_INTEGER: Resolume draws an integer param
	// as a -/+ stepper with no drag, which across 128 positions is unusable --
	// the same reason Echoes is a slider. The value is rounded to whole pixels
	// where the shader gets it, not here.
	AddRangedParam( PT_TILE_SIZE, "Tile Size", tileSizePx, kTileSizeMin, kTileSizeMax );

	SetParamInfo( PT_COLOR_SOURCE, "Color", FF_TYPE_OPTION, static_cast< float >( colorSource ) );
	SetParamElements( PT_COLOR_SOURCE, { "Pattern", "Sample" }, { 0.0f, 1.0f }, false );

	// Matrix (digital rain) is APPENDED as the fourth element, so it shifts no
	// parameter index and a saved Rainbow/Minimal/Texture comes back as it
	// was. It is the only mode with its own column-wise logic instead of a
	// variant of the per-tile envelope -- see the Matrix branch in tiler.frag.
	SetParamInfo( PT_MODE, "Mode", FF_TYPE_OPTION, static_cast< float >( mode ) );
	SetParamElements( PT_MODE, { "Rainbow", "Minimal", "Texture", "Matrix" }, { 0.0f, 1.0f, 2.0f, 3.0f }, false );

	// -- Pattern block --
	SetParamInfo( PT_PHASE, "Phase", FF_TYPE_STANDARD, phase );

	AddRangedParam( PT_ANIM_SPEED, "Speed", animSpeed, kAnimSpeedMin, kAnimSpeedMax );

	SetParamInfo( PT_LENGTH, "Length", FF_TYPE_STANDARD, length );
	SetParamInfo( PT_SEED, "Seed", FF_TYPE_STANDARD, seed );
	SetParamInfo( PT_RANDOMISE, "Randomise", FF_TYPE_STANDARD, randomise );
	SetParamInfo( PT_FAN_COMP, "Fan Comp", FF_TYPE_STANDARD, fanComp );
	SetParamInfo( PT_MIRROR_SLICE_X, "Mirror Slice X", FF_TYPE_BOOLEAN, mirrorSliceX ? 1.0f : 0.0f );
	SetParamInfo( PT_MIRROR_SLICE_Y, "Mirror Slice Y", FF_TYPE_BOOLEAN, mirrorSliceY ? 1.0f : 0.0f );
	SetParamInfo( PT_MIRROR_COMP, "Mirror Comp", FF_TYPE_BOOLEAN, mirrorComp ? 1.0f : 0.0f );

	RegisterColorParam( PT_TILE_H, "Tile Color", tileColor );

	// -- Shape block --
	SetParamInfo( PT_SHAPE, "Shape", FF_TYPE_OPTION, static_cast< float >( shape ) );
	SetParamElements( PT_SHAPE, { "Square", "Circle" }, { 0.0f, 1.0f }, false );

	SetParamInfo( PT_RADIUS, "Radius", FF_TYPE_STANDARD, radius );
	// Defaults to 0, unlike the real product's 1. A crisp tile immediately
	// reads as "the effect is working"; a soft one on first load is
	// indistinguishable from an accidental blur.
	SetParamInfo( PT_SOFTNESS, "Softness", FF_TYPE_STANDARD, softness );
	SetParamInfo( PT_EDGE_ONLY, "Edge Only", FF_TYPE_BOOLEAN, edgeOnly ? 1.0f : 0.0f );

	// -- Grid block --
	AddRangedParam( PT_GRID_SIZE, "Grid Size", gridSizePx, kGridSizeMin, kGridSizeMax );

	// Alpha 0: no grid until it is explicitly asked for. Grid Size alone must
	// not draw anything, or every fresh instance arrives pre-decorated.
	RegisterColorParam( PT_GRID_H, "Grid Color", gridColor );

	SetParamInfo( PT_SHOW_ORIGINAL, "Show Original", FF_TYPE_BOOLEAN, showOriginal ? 1.0f : 0.0f );

	// Load BOTH files now, at construction, rather than waiting for the first
	// ProcessOpenGL call -- Resolume only calls ProcessOpenGL while the effect
	// is actually rendering, so loading there meant the plugin knew about zero
	// slices from the moment it was added until something rendered, which reads
	// as "the plugin does nothing at all." Must come after the
	// SetParamInfo/SetParamElements calls above, which the dropdown rebuild
	// depends on.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Tiler: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );

	status.Begin( "Tiler", instanceId );
}

TilerPlugin::~TilerPlugin()
{
	// Paired with the creation log above: an instance created and destroyed in
	// the same instant never reached InitGL, which is what the SDK does when a
	// parameter setter returns FF_FAIL.
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Tiler: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

// cachedStepSets[ i ][ k ] = step k of cachedSequences[ i ] as a hash set.
// Rebuilt on every reparse (and on the clear when the file goes away), so it
// can never index a sequence list it wasn't built from.
void TilerPlugin::RebuildStepSets()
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

// Per-slice QuadArea, parallel to allSlicesFromFile and rebuilt on every
// reparse: the column sort used to recompute it twice per comparison.
void TilerPlugin::RebuildSliceGeometryCache()
{
	sliceAreaFromFile.resize( allSlicesFromFile.size() );
	for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		sliceAreaFromFile[ i ] = QuadArea( allSlicesFromFile[ i ] );
}

void TilerPlugin::RegisterColorParam( unsigned int baseIndex, const char* label, const HSBAColor& defaultValue )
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

std::string TilerPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

// Not static: which file this instance reads depends on the Project dropdown.
// The reload below already reparses whenever the resolved path changes, so
// switching project takes effect within a frame.
std::string TilerPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void TilerPlugin::ReloadScreensetupIfChanged()
{
	const std::string resolvedPath = ResolveScreensetupPath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	// When AdvancedOutput.xml is only a `presetFile` pointer, editing the setup
	// in Arena rewrites the *preset* and leaves the pointer alone -- so watching
	// the pointer's mtime alone would never notice a change.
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
		// Vedenje ostane isto (0 rezin), le v logu se loči.
		if( !parsed )
		{
			FFGLLog::LogToHost( ( "Tiler: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through unmasked" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Tiler: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
			                      ") not found (or not valid XML) in " + dirs + " -- 0 slices, the clip passes through unmasked" )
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

		std::string msg = "Tiler: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath;
		if( compWidth > 0.0f && compHeight > 0.0f )
			msg += " (XML composition " + std::to_string( static_cast< int >( compWidth ) ) + "x" + std::to_string( static_cast< int >( compHeight ) ) + ")";
		FFGLLog::LogToHost( msg.c_str() );

		// Every slice, not just the count. The repo's own debugging rule (see
		// ../CLAUDE.md) is to compare these lines against Arena and look for a Y
		// mirror BEFORE suspecting sequences or the parser -- that rule exists
		// because a mirrored shader cost Chaser a full round of work aimed at
		// the wrong layer. Logged only on an actual reparse, so it costs nothing
		// per frame.
		for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		{
			const SliceInfo& s = allSlicesFromFile[ i ];
			char             line[ 320 ];
			std::snprintf( line, sizeof( line ),
			               "Tiler:   slice[%zu] '%s' centre(%.0f,%.0f) quad(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)",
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
		FFGLLog::LogToHost( ( "Tiler: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

void TilerPlugin::ReloadSequenceFileIfChanged()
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
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 ..."). Vedenje ostane isto kot pri prazni datoteki.
		if( parsed )
			FFGLLog::LogToHost( ( "Tiler: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s), " +
			                      std::to_string( cachedViews.size() ) + " view(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s) from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "Tiler: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences, views or hidden list (same as an empty file)" )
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
		RebuildStepSets();
		FFGLLog::LogToHost( ( "Tiler: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateViewDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

void TilerPlugin::UpdateSequenceDropdownIfChanged()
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

	// A list holding only its permanent first entry is what a missing,
	// half-written or unparseable file looks like as well as a genuinely empty
	// project. Neither case may overwrite the remembered selection, or one bad
	// read would permanently reset Sequence/Pattern to "All Slices"/"Off" even
	// after the file comes back. Taken before the placeholders are inserted.
	const bool haveUserSequences = !userNames.empty();
	const bool havePatterns      = !patternNames.empty();

	// Same inverted default as Outliner, and for the same reason: Chaser with no
	// sequence selected lights nothing, but a Tiler with no sequence must tile
	// EVERYTHING (the real product's "View: All"). Entry 0 is a permanent "All
	// Slices" meaning no gating at all, and userSequenceIndices are offset by
	// one from here on.
	userNames.insert( userNames.begin(), "All Slices" );

	// "Off" is always first in Pattern and always means "use Sequence instead",
	// so the two dropdowns never fight over which one is playing.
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

void TilerPlugin::UpdateViewDropdownIfChanged()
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
			FFGLLog::LogToHost( ( "Tiler: view '" + selectedViewName + "' is gone, falling back to All" ).c_str() );
	}
	viewIndex = newIndex;
	if( haveViews )
		selectedViewName = newIndex > 0 ? viewNames[ static_cast< size_t >( newIndex - 1 ) ] : std::string();
}

FFResult TilerPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "tiler.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "tiler.frag" );

	// Logged unconditionally (once per instance load, so it costs nothing).
	// Without it an InitGL failure is completely invisible: Resolume just
	// silently never calls ProcessOpenGL, and quad.Initialise() in particular
	// reports nothing at all on failure.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Tiler: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Tiler: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Tiler: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// One RGBA32F texture, one column per slice and 4 rows tall, holding all
	// slice geometry, the sequence gate and the per-slice pattern constants
	// (see shaders/tiler.frag for the layout). NEAREST filtering and texelFetch
	// mean no interpolation ever touches these values.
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
		std::snprintf( buf, sizeof( buf ), "Tiler: GL_MAX_TEXTURE_SIZE %d -> slice cap %zu%s", maxTextureSize, sliceCapacity,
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
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( sliceCapacity ), 4, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );// hand the context back in its default state

	FFGLLog::LogToHost( "Tiler: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult TilerPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Tiler: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	// Both reloads run before the input-texture check on purpose: keeping the
	// plugin's view of these files live must not depend on there being a frame
	// to draw. A clip with no content yields no input texture, and a reload
	// placed below the check would then never run at all.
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
	// slices are dropped entirely: never tiled, and excluded from the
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
			FFGLLog::LogToHost( ( "Tiler: " + std::to_string( allViewSlices.size() ) + " visible slices, only the first " +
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
	// ONLY ones tiled and the only ones in the hit test, so a slice that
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
	// slice keeps the SAME key -- the same pattern, the same Randomise scatter
	// -- in every view it appears in. A slice that is only in a view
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
		int                                          hiddenRank  = 0;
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
				FFGLLog::LogToHost( ( "Tiler: view '" + chosenView->name + "' has " + std::to_string( inViewTotal ) +
				                      " slices, only the first " + std::to_string( sliceCapacity ) + " (file order) are drawn" )
				                        .c_str() );
			}
		}
		else
		{
			lastViewTruncatedFrom = 0;
		}
	}

	const int totalSlots = static_cast< int >( visibleSlices.size() );

	// "All", ko so vse naložene rezine skrite ("Hide all"): to mora izgledati,
	// kot da je skrita vsaka rezina posebej (vsak piksel gre po poti "izven
	// vseh rezin", Show Original odloči), nikoli kot passthrough "nič
	// naloženo". Prej je to varovalo le prazen View. Prehod v log enkrat.
	// drawNothing pokrije oba primera; "All" brez naloženih rezin ostane
	// passthrough.
	const bool allSlicesHidden = !chosenView && totalSlots == 0 && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Tiler: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; nothing is drawn" )
		                              .c_str()
		                        : ( chosenView ? "Tiler: view '" + chosenView->name + "' selected (left All with every slice hidden); " +
		                                             std::to_string( totalSlots ) + " slice(s) in it"
		                                       : allSlicesFromFile.empty() ? std::string( "Tiler: no slices loaded any more (were all hidden)" )
		                                                                   : std::string( "Tiler: slices visible again (no longer all hidden)" ) )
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
			FFGLLog::LogToHost( ( "Tiler: view " + viewSummary +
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

	// ---- Per-slice gate and pattern constants ----
	// The wall's centre is the MEAN of the visible slice centres, not the
	// bounding box centre, so one outlying slice can't drag "the middle"
	// somewhere the eye doesn't agree with. Measured over "All", not over the
	// view -- and so are Mirror Comp's partners below: Fan Comp and the mirror
	// pairing are then the same for a slice in every view, like its key. Only
	// when "All" is empty (everything hidden, a view showing some of it) does
	// the drawn set stand in.
	const std::vector< const SliceInfo* >& refSlices = allViewSlices.empty() ? visibleSlices : allViewSlices;
	const int                              refCount  = static_cast< int >( refSlices.size() );
	// Reference slice r has key r when refSlices is "All"; in the fallback case
	// it is the drawn slice r, whose key is sliceKeys[ r ].
	auto refKey = [ & ]( int r ) { return allViewSlices.empty() ? sliceKeys[ static_cast< size_t >( r ) ] : r; };
	auto centreOf = []( const SliceInfo& s, float& x, float& y ) {
		x = ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f;
		y = ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f;
	};

	std::vector< float > refCentreX( static_cast< size_t >( refCount ), 0.0f );
	std::vector< float > refCentreY( static_cast< size_t >( refCount ), 0.0f );
	float                wallCentreX = 0.0f, wallCentreY = 0.0f;
	for( int r = 0; r < refCount; ++r )
	{
		centreOf( *refSlices[ static_cast< size_t >( r ) ], refCentreX[ static_cast< size_t >( r ) ], refCentreY[ static_cast< size_t >( r ) ] );
		wallCentreX += refCentreX[ static_cast< size_t >( r ) ];
		wallCentreY += refCentreY[ static_cast< size_t >( r ) ];
	}
	if( refCount > 0 )
	{
		wallCentreX /= static_cast< float >( refCount );
		wallCentreY /= static_cast< float >( refCount );
	}

	float maxDistFromCentre = 1.0f;
	for( int r = 0; r < refCount; ++r )
		maxDistFromCentre = std::max( maxDistFromCentre,
		                              std::hypot( refCentreX[ static_cast< size_t >( r ) ] - wallCentreX,
		                                          refCentreY[ static_cast< size_t >( r ) ] - wallCentreY ) );

	// Centres of the slices actually drawn (in "All" these equal refCentre*).
	std::vector< float > centreX( static_cast< size_t >( totalSlots ), 0.0f );
	std::vector< float > centreY( static_cast< size_t >( totalSlots ), 0.0f );
	for( int i = 0; i < totalSlots; ++i )
		centreOf( *visibleSlices[ static_cast< size_t >( i ) ], centreX[ static_cast< size_t >( i ) ], centreY[ static_cast< size_t >( i ) ] );

	std::vector< float > sliceGate( static_cast< size_t >( totalSlots ), 1.0f );
	std::vector< float > sliceFan( static_cast< size_t >( totalSlots ), 0.0f );
	std::vector< float > sliceKey( static_cast< size_t >( totalSlots ), 0.0f );

	for( int i = 0; i < totalSlots; ++i )
	{
		const SliceInfo&   s         = *visibleSlices[ static_cast< size_t >( i ) ];
		const std::string& sliceName = s.sliceName;

		// -- Sequence gate. No sequence selected ("All Slices") means every
		// slice is fully on: that is what a plain Tiler does, and it is the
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

				// How long ago this hit fired, measured in steps. Echoes HOLDS it
				// fully visible for that many extra steps, and only then does
				// Sustain/Release fade it over one final step -- same semantics as
				// Chaser, where stretching the whole envelope instead was reported
				// as "Echoes 1 looks like no echo whatsoever."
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

		// Fan Comp offsets each slice's tile phase by its distance from the
		// wall's centre, so on a real wall the animation propagates outward as a
		// ripple instead of firing everywhere at once. This is a wall-SCALE
		// control: on a 4-slice test setup it does almost nothing visible, and
		// that reaction says nothing about the parameter (see Outliner/CLAUDE.md,
		// "Fan is a wall-scale control").
		// Capped at 1: a view-only slice can sit further out than any slice of
		// "All" (in "All" itself the cap never bites).
		sliceFan[ static_cast< size_t >( i ) ] = std::min( 1.0f, std::hypot( centreX[ static_cast< size_t >( i ) ] - wallCentreX,
		                                                                     centreY[ static_cast< size_t >( i ) ] - wallCentreY ) /
		                                                             maxDistFromCentre );

		// The shader's pattern key for this slice: its stable key (see the view
		// selection above), which in "All" is just its index i.
		sliceKey[ static_cast< size_t >( i ) ] = static_cast< float >( sliceKeys[ static_cast< size_t >( i ) ] );
	}

	// Mirror Comp: give a slice and its mirror image across the wall's vertical
	// centre line the SAME pattern key, so the two halves of the wall play
	// identically. Resolved here rather than in the shader because it needs
	// every slice's centroid, which the shader doesn't have. The search is
	// O(N^2) and only runs when the checkbox is on -- and, since N went to
	// 1024, only when its inputs actually changed: 1M hypot() calls a frame
	// were ~1.6 ms of CPU for an answer that only moves when the wall, the
	// hidden list or the view does. The cache compares the exact inputs
	// (centres, keys, wall centre), so a hit is the identical result by
	// construction rather than a guess about what might have changed.
	//
	// min(key, partner's key) rather than the partner outright, so the pairing
	// is symmetric: both slices must land on the same key or they still differ.
	// On a wall with no mirror partner the nearest match is the slice itself,
	// which degenerates back to the identity with no special case.
	//
	// The partner is searched in "All" (refSlices), not only among the drawn
	// slices, so a slice pairs with the same partner -- and plays the same
	// pattern -- in every view, even one that leaves its partner out. In "All"
	// this is exactly the old search: the drawn slices ARE refSlices, key == i.
	const bool mirrorInputsUnchanged = mirrorCache.valid && mirrorCache.wallCentreX == wallCentreX &&
	                                   mirrorCache.refIsAll == !allViewSlices.empty() &&
	                                   mirrorCache.centreX == centreX && mirrorCache.centreY == centreY &&
	                                   mirrorCache.refCentreX == refCentreX && mirrorCache.refCentreY == refCentreY &&
	                                   mirrorCache.sliceKeys == sliceKeys;
	if( mirrorComp && refCount > 1 && mirrorInputsUnchanged )
	{
		sliceKey = mirrorCache.result;
	}
	else if( mirrorComp && refCount > 1 )
	{
		for( int i = 0; i < totalSlots; ++i )
		{
			const float targetX = 2.0f * wallCentreX - centreX[ static_cast< size_t >( i ) ];
			const float targetY = centreY[ static_cast< size_t >( i ) ];

			const int ownKey   = sliceKeys[ static_cast< size_t >( i ) ];
			int       best     = ownKey;
			float     bestDist = std::hypot( centreX[ static_cast< size_t >( i ) ] - targetX,
			                                 centreY[ static_cast< size_t >( i ) ] - targetY );
			for( int r = 0; r < refCount; ++r )
			{
				const float d = std::hypot( refCentreX[ static_cast< size_t >( r ) ] - targetX,
				                            refCentreY[ static_cast< size_t >( r ) ] - targetY );
				if( d < bestDist )
				{
					bestDist = d;
					best     = refKey( r );
				}
			}
			sliceKey[ static_cast< size_t >( i ) ] = static_cast< float >( std::min( ownKey, best ) );
		}
		mirrorCache.valid       = true;
		mirrorCache.wallCentreX = wallCentreX;
		mirrorCache.refIsAll    = !allViewSlices.empty();
		mirrorCache.centreX     = centreX;
		mirrorCache.centreY     = centreY;
		mirrorCache.refCentreX  = refCentreX;
		mirrorCache.refCentreY  = refCentreY;
		mirrorCache.sliceKeys   = sliceKeys;
		mirrorCache.result      = sliceKey;
	}

	// ---- Column order: smallest quad first ----
	// tiler.frag's hit test is first-match-wins over the texture columns, so a
	// slice nested inside a bigger one (e.g. three concentric squares) was only
	// reachable if it happened to sit before the big one in Resolume's XML;
	// otherwise the big one won every pixel of the overlap. Writing columns
	// smallest-first fixes that.
	//
	// Only the COLUMN order is permuted, never visibleSlices itself. Everything
	// above -- the pattern key (= file-order key, i in "All"), Mirror Comp's
	// min(key, partner), the wall centre -- is keyed on file order, and sorting
	// visibleSlices would hand every slice a different key and so change how
	// every saved composition looks. The shader only ever reads the hit
	// column's own data (its pattern key travels in row 2, never derived from
	// the column number), so a permutation is invisible to it. stable_sort
	// keeps file order among equal areas, i.e. a wall of identical panels
	// uploads exactly as before.
	std::vector< int > columnOrder( static_cast< size_t >( totalSlots ) );
	for( int i = 0; i < totalSlots; ++i )
		columnOrder[ static_cast< size_t >( i ) ] = i;
	// Areas come from the reparse cache (the same QuadArea values the sort used
	// to recompute twice per comparison), so the order is unchanged.
	std::vector< float > sliceArea( static_cast< size_t >( totalSlots ) );
	for( int i = 0; i < totalSlots; ++i )
		sliceArea[ static_cast< size_t >( i ) ] =
		    sliceAreaFromFile[ static_cast< size_t >( visibleSlices[ static_cast< size_t >( i ) ] - allSlicesFromFile.data() ) ];
	std::stable_sort( columnOrder.begin(), columnOrder.end(),
	                  [ &sliceArea ]( int a, int b ) { return sliceArea[ static_cast< size_t >( a ) ] < sliceArea[ static_cast< size_t >( b ) ]; } );

	// ---- Upload slice data into the RGBA32F texture and draw ----
	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	if( totalSlots > 0 )
	{
		std::vector< float > rowVerts01( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowVerts23( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowAnim( static_cast< size_t >( totalSlots ) * 4, 0.0f );
		std::vector< float > rowBounds( static_cast< size_t >( totalSlots ) * 4 );
		for( int column = 0; column < totalSlots; ++column )
		{
			// i is the slice's index in visibleSlices (what every per-slice
			// vector above is indexed by); column is where it lands in the
			// texture.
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
			rowAnim[ o + 1 ] = sliceFan[ static_cast< size_t >( i ) ];
			rowAnim[ o + 2 ] = sliceKey[ static_cast< size_t >( i ) ];

			// The parser already keeps a bounding box of the 4 vertices. It must
			// never be used as the hit test (rotated slices), but it is a very
			// cheap reject: 4 compares instead of 4 cross products, for every
			// slice the pixel isn't anywhere near -- which is nearly all of them
			// on an 80-slice wall.
			rowBounds[ o + 0 ] = s.minX;
			rowBounds[ o + 1 ] = s.minY;
			rowBounds[ o + 2 ] = s.maxX;
			rowBounds[ o + 3 ] = s.maxY;
		}

		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts01.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts23.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowAnim.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 3, totalSlots, 1, GL_RGBA, GL_FLOAT, rowBounds.data() );
		sliceGrid.Update( SliceGrid::Reject::BoundingBox, rowVerts01.data(), rowVerts23.data(), rowBounds.data(), totalSlots,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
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
	// "All" brez naloženih rezin ostane SliceCount 0, shaderjev passthrough.
	shader.Set( "SliceCount", drawNothing ? 1 : totalSlots );

	// Whole pixels, exactly as when Tile Size was an integer param: the slider
	// is continuous now, but a fractional pitch would put tile edges between
	// LED pixels and smear every one of them across two.
	const float tileSizeWholePx = static_cast< float >( std::max( 1, RoundToInt( tileSizePx ) ) );
	shader.Set( "TileSizePx", tileSizeWholePx );
	shader.Set( "ColorSource", colorSource );
	shader.Set( "Mode", mode );

	// Two independent ways to move the pattern, added together, and BOTH are
	// seamless at the loop point:
	//   * Phase -- animate it with the host (timeline / BPM Sync / FFT). One
	//     full sweep of 0..1 is exactly one cycle, so when the timeline snaps
	//     back to 0 the fract() in the shader lands on the identical value. This
	//     only holds because Speed does not scale it.
	//   * Speed -- a free-running rate in cycles per second off the shared
	//     clock, which never resets and so can never jump. Phase can stay
	//     static, or be used as an offset on top.
	shader.Set( "Phase", phase + static_cast< float >( std::fmod( GetSharedClockSeconds() * animSpeed, 1.0 ) ) );
	shader.Set( "Length", length );
	shader.Set( "Seed", std::max( 0, RoundToInt( seed * kSeedDecks ) ) );
	shader.Set( "Randomise", randomise );
	shader.Set( "FanComp", fanComp );
	shader.Set( "MirrorSliceX", mirrorSliceX ? 1.0f : 0.0f );
	shader.Set( "MirrorSliceY", mirrorSliceY ? 1.0f : 0.0f );

	float tileR, tileG, tileB;
	HSVtoRGB( tileColor.h, tileColor.s, tileColor.b, tileR, tileG, tileB );
	shader.Set( "TileColor", tileR, tileG, tileB, tileColor.a );

	shader.Set( "Shape", static_cast< float >( shape ) );
	shader.Set( "Radius", radius );
	shader.Set( "Softness", softness );
	shader.Set( "EdgeOnly", edgeOnly ? 1.0f : 0.0f );

	shader.Set( "GridSizePx", gridSizePx );
	float gridR, gridG, gridB;
	HSVtoRGB( gridColor.h, gridColor.s, gridColor.b, gridR, gridG, gridB );
	shader.Set( "GridColor", gridR, gridG, gridB, gridColor.a );

	shader.Set( "ShowOriginal", showOriginal ? 1.0f : 0.0f );

	if( !loggedRenderDiagnostics )
	{
		loggedRenderDiagnostics = true;
		char        buf[ 640 ];
		const bool  haveSlice = totalSlots > 0;
		const auto& s0        = haveSlice ? *visibleSlices[ 0 ] : SliceInfo{};
		std::snprintf( buf, sizeof( buf ),
		               "Tiler: first render -- viewport %ux%u, tex %ux%u (hw %ux%u), maxUV %.3f,%.3f | slices %d, uniformLoc SliceData=%d | view '%s' | sequence '%s' steps %d step=%.3f | tileSize %.0f px | wallCentre(%.0f,%.0f) | slice[0] '%s' v0(%.0f,%.0f) v2(%.0f,%.0f) gate %.2f fan %.2f",
		               currentViewport.width, currentViewport.height,
		               inputTexture.Width, inputTexture.Height, inputTexture.HardwareWidth, inputTexture.HardwareHeight,
		               maxUV.s, maxUV.t,
		               totalSlots,
		               shader.FindUniform( "SliceData" ),
		               chosenView ? chosenView->name.c_str() : "All",
		               chosen ? chosen->name.c_str() : "(All Slices)", effectiveStepCount, step,
		               tileSizeWholePx,
		               wallCentreX, wallCentreY,
		               haveSlice ? s0.sliceName.c_str() : "-",
		               s0.x0, s0.y0, s0.x2, s0.y2,
		               haveSlice ? sliceGate[ 0 ] : -1.0f,
		               haveSlice ? sliceFan[ 0 ] : 0.0f );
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

FFResult TilerPlugin::DeInitGL()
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

FFResult TilerPlugin::SetFloatParameter( unsigned int dwIndex, float value )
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

	case PT_TILE_SIZE:
		tileSizePx = std::min( std::max( value, kTileSizeMin ), kTileSizeMax );
		break;
	case PT_COLOR_SOURCE:
		colorSource = RoundToInt( value );
		break;
	case PT_MODE:
		mode = RoundToInt( value );
		break;

	case PT_PHASE:
		phase = value;
		break;
	case PT_ANIM_SPEED:
		animSpeed = std::min( std::max( value, kAnimSpeedMin ), kAnimSpeedMax );
		break;
	case PT_LENGTH:
		length = value;
		break;
	case PT_SEED:
		seed = value;
		break;
	case PT_RANDOMISE:
		randomise = value;
		break;
	case PT_FAN_COMP:
		fanComp = value;
		break;
	case PT_MIRROR_SLICE_X:
		mirrorSliceX = value != 0.0f;
		break;
	case PT_MIRROR_SLICE_Y:
		mirrorSliceY = value != 0.0f;
		break;
	case PT_MIRROR_COMP:
		mirrorComp = value != 0.0f;
		break;
	case PT_TILE_H:
		tileColor.h = value;
		break;
	case PT_TILE_H + 1:
		tileColor.s = value;
		break;
	case PT_TILE_H + 2:
		tileColor.b = value;
		break;
	case PT_TILE_H + 3:
		tileColor.a = value;
		break;

	case PT_SHAPE:
		shape = RoundToInt( value );
		break;
	case PT_RADIUS:
		radius = value;
		break;
	case PT_SOFTNESS:
		softness = value;
		break;
	case PT_EDGE_ONLY:
		edgeOnly = value != 0.0f;
		break;

	case PT_GRID_SIZE:
		gridSizePx = std::min( std::max( value, kGridSizeMin ), kGridSizeMax );
		break;
	case PT_GRID_H:
		gridColor.h = value;
		break;
	case PT_GRID_H + 1:
		gridColor.s = value;
		break;
	case PT_GRID_H + 2:
		gridColor.b = value;
		break;
	case PT_GRID_H + 3:
		gridColor.a = value;
		break;

	case PT_SHOW_ORIGINAL:
		showOriginal = value != 0.0f;
		break;

	default:
	{
		// NEVER return FF_FAIL for an unknown index. The SDK's instantiateGL
		// pushes every parameter's default into a freshly built instance
		// *before* calling InitGL, and deletes the whole instance the moment any
		// setter returns FF_FAIL -- so a single unexpected index silently means
		// the effect is never initialised and never renders, with nothing logged
		// anywhere. Log and carry on instead.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Tiler: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}

	return FF_SUCCESS;
}

FFResult TilerPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	// Tiler has no text parameters, but the host may still address one (e.g. a
	// stale index from a composition saved by an older build). Same reasoning as
	// above: never fail, or the instance gets deleted.
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Tiler: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float TilerPlugin::GetFloatParameter( unsigned int index )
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

	case PT_TILE_SIZE:
		return tileSizePx;
	case PT_COLOR_SOURCE:
		return static_cast< float >( colorSource );
	case PT_MODE:
		return static_cast< float >( mode );

	case PT_PHASE:
		return phase;
	case PT_ANIM_SPEED:
		return animSpeed;
	case PT_LENGTH:
		return length;
	case PT_SEED:
		return seed;
	case PT_RANDOMISE:
		return randomise;
	case PT_FAN_COMP:
		return fanComp;
	case PT_MIRROR_SLICE_X:
		return mirrorSliceX ? 1.0f : 0.0f;
	case PT_MIRROR_SLICE_Y:
		return mirrorSliceY ? 1.0f : 0.0f;
	case PT_MIRROR_COMP:
		return mirrorComp ? 1.0f : 0.0f;
	case PT_TILE_H:
		return tileColor.h;
	case PT_TILE_H + 1:
		return tileColor.s;
	case PT_TILE_H + 2:
		return tileColor.b;
	case PT_TILE_H + 3:
		return tileColor.a;

	case PT_SHAPE:
		return static_cast< float >( shape );
	case PT_RADIUS:
		return radius;
	case PT_SOFTNESS:
		return softness;
	case PT_EDGE_ONLY:
		return edgeOnly ? 1.0f : 0.0f;

	case PT_GRID_SIZE:
		return gridSizePx;
	case PT_GRID_H:
		return gridColor.h;
	case PT_GRID_H + 1:
		return gridColor.s;
	case PT_GRID_H + 2:
		return gridColor.b;
	case PT_GRID_H + 3:
		return gridColor.a;

	case PT_SHOW_ORIGINAL:
		return showOriginal ? 1.0f : 0.0f;
	}

	return 0.0f;
}
