#include "ChaserBlendPlugin.h"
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
// The complete parameter set, flat and in panel order -- no SetParamGroup
// calls anywhere on purpose (groups render in Resolume as collapsed sections;
// see ../Chaser). The visible part is Chaser's panel exactly, in Chaser's
// order, minus Scaling (see CLAUDE.md -> "Why no Scaling").
//
// PT_OPACITY is index 0 ON PURPOSE. Arena does not expose a mixer's FIRST
// parameter at all (measured by the stoatworks FFGL mixers on Arena 7.27.1
// Windows and 7.29 macOS), so whatever sits at 0 is stuck at its default --
// and it binds a mixer parameter NAMED "Opacity" to the layer's (here also
// the effect's) opacity fader. Putting Opacity at 0 is right under either
// reading: hidden from the panel, driven by the fader. Default 1 = full
// strength, so even a host that never drives it plays the whole chase.
//
// This is a brand-new plugin (ID P6CB), so there are no saved compositions
// whose indices could shift. From here on: never reorder, append only.
constexpr unsigned int PT_OPACITY  = 0;
constexpr unsigned int PT_PROJECT  = 1;
constexpr unsigned int PT_PATTERN  = 2;
constexpr unsigned int PT_SEQUENCE = 3;
constexpr unsigned int PT_STEP     = 4;
constexpr unsigned int PT_ECHOES   = 5;
constexpr unsigned int PT_SUSTAIN  = 6;
constexpr unsigned int PT_RELEASE  = 7;
// Right after Release, as in Chaser.
constexpr unsigned int PT_ENVELOPE = 8;

constexpr float kEchoesMin = 0.0f;
// Echoes is a FF_TYPE_STANDARD *slider* (see PT_ECHOES), not FF_TYPE_INTEGER:
// Resolume draws an integer param as a -/+ stepper, which the user could not
// drag ("echos ni na sliderju ... da ni samo tako 0 1"). Standard makes it a
// draggable slider like Sustain/Release, and echoes is kept fractional so the
// tail length is continuously adjustable (holdSteps below takes a float fine).
// Range 0-8: the useful values (0-4, per the docs' "Echoes to 4") sit across
// the first half of the slider; more than 8 steps of hold is better authored
// as held steps in the editor.
constexpr float kEchoesMax = 8.0f;

// How many slices one instance draws: the width of the SliceData texture
// (one column per slice). Was 256, sized against the user's ~80-slice wall;
// raised to 1024 for big pixel-mapped walls (Phase C). The texture is
// 1024 x 3 RGBA32F = 48 KB, and OpenGL 4.1 core guarantees
// GL_MAX_TEXTURE_SIZE >= 16384 (the M3 Pro reports 16384), so there is
// headroom both ways. Anything past the cap is dropped -- and logged, see
// ProcessOpenGL: a silent cut reads as "these slices are broken".
constexpr size_t kMaxSlices = 1024;

int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}

// How far the wet input reaches into a fully lit slice, from the Opacity
// fader. Doubled and clamped so BOTH 50% and 100% give the full blend:
//  - 50% is what the commercial product's docs tell you to set ("you will
//    need to set the effect Opacity to 50% to get the best result"), and is
//    where Resolume's own blend modes show their pure blend;
//  - 100% is every effect's and layer's default, and a blend that did nothing
//    at the default would read as broken.
// Below 50% the chase fades out linearly to the bare dry input at 0%.
// Resolume's own convention (50..100% fading on to the pure wet input) is
// deliberately not copied: the pure wet input is what Blend Mode "Alpha"
// already is, and it would make the default 100% look like no chase at all.
// Unverified in Arena -- see CLAUDE.md "Opacity" for what to check first.
float BlendStrength( float opacity )
{
	return std::min( std::max( opacity * 2.0f, 0.0f ), 1.0f );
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

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (CHASER_BLEND_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../ChaserBlend.bundle/Contents/MacOS/ChaserBlend -> .../ChaserBlend.bundle/Contents/Resources).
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
	return CHASER_BLEND_SHADER_DIR;
#endif
}

// Shader sources load from disk at InitGL for a fast dev loop. InitGL runs
// once per instance load, so a shader edit still needs the effect removed
// and re-added in Resolume.
std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "ChaserBlend: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// One step's slice names as a hash set, built once per sequence reparse
// (ChaserBlendPlugin::RebuildStepSets). The per-frame gate loop asks "is slice X
// in step N" up to slices x (Echoes window) times a frame, and against the
// step's plain name list that is a linear string scan: measured 4 ms/frame at
// 1024 slices for a 16-step sequence lighting half the wall with Echoes 8 --
// a quarter of a 60 fps frame spent on string compares. Against the set it is
// one hash lookup (see scratchpad bench in the Phase C notes).
using StepNameSet = std::unordered_set< std::string >;

bool StepContains( const std::vector< std::string >& names, const std::string& sliceName )
{
	return std::find( names.begin(), names.end(), sliceName ) != names.end();
}
bool StepContains( const StepNameSet& names, const std::string& sliceName )
{
	return names.count( sliceName ) != 0;
}

// Templated over the step type so the same function answers for the parsed
// name lists (what the test harness feeds it) and for the hash sets the
// plugin actually plays from -- one membership rule, two speeds.
template< typename Step >
bool IsSliceActiveInStep( const std::vector< Step >& stepList, int step, const std::string& sliceName )
{
	if( stepList.empty() || step < 0 || step >= static_cast< int >( stepList.size() ) )
		return false;
	return StepContains( stepList[ static_cast< size_t >( step ) ], sliceName );
}

// Shoelace formula on the real (possibly rotated) quad -- never the bbox,
// same rule as everywhere else this repo does point-in-slice work. Used to
// order slices so a smaller one nested inside a bigger one (e.g. three
// concentric squares) is checked -- and wins -- before the bigger one in
// chaser_blend.frag's first-match-wins loop.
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

// What the Sequence dropdown shows when the project has no authored
// sequences. It means what it says: with nothing chosen every slice is lit,
// so adding the effect to a project with no sequences yet masks the clip to
// the wall instead of blacking it out. Same label and meaning as Outliner's
// and Tiler's permanent first entry.
const char kNoSequenceLabel[] = "All Slices";

// Entry 0 of the Envelope dropdown, always present: the Sustain/Release fade
// exactly as it was before envelopes existed, so an untouched dropdown (and
// every composition saved before it) plays unchanged.
const char kLinearEnvelopeLabel[] = "Linear";

// The gate of one hit, `age` after it fired (in steps here; Bumper and Random
// carry the same function in seconds): fully lit through the Echoes `hold`,
// then faded over one final `duration`. With no envelope that fade is
// Sustain/Release exactly as before; with one it is the authored curve at
// t = 0..1 through that final step. Past the final step the hit is over and
// reads 0 either way -- an envelope that doesn't end at 0 is cut there, just
// as Linear always reached 0 by Release <= 1. A free function so the test
// harness can drive it without GL.
float HitGate( double age, double hold, double duration, float clampedSustain, float clampedRelease, const ChaserEnvelope* envelope )
{
	if( age < hold )
		return 1.0f;// still inside the Echoes hold

	const float t = static_cast< float >( ( age - hold ) / std::max( duration, 1e-5 ) );
	if( envelope != nullptr )
		return t < 1.0f ? SampleEnvelope( *envelope, t ) : 0.0f;
	if( t < clampedSustain )
		return 1.0f;
	if( t < clampedRelease )
		return 1.0f - ( t - clampedSustain ) / std::max( clampedRelease - clampedSustain, 1e-5f );
	return 0.0f;
}

// One slice's gate at the current Step: look back up to windowLength steps
// for the most recent step that lit it, and gate that hit by its age. Lifted
// out of ProcessOpenGL unchanged so the test harness can drive it.
template< typename Step >
float SliceGateAtStep( const std::vector< Step >& steps, const std::string& sliceName,
                       int stepFloor, float stepFrac, int effectiveStepCount, int windowLength, float holdSteps,
                       float clampedSustain, float clampedRelease, const ChaserEnvelope* envelope )
{
	for( int k = 0; k < windowLength; ++k )
	{
		const int stepToCheck = FloorModInt( stepFloor - k, effectiveStepCount );
		if( !IsSliceActiveInStep( steps, stepToCheck, sliceName ) )
			continue;

		// How long ago this hit fired, measured in steps; the final step's
		// fade is one step long.
		const float ageSteps = static_cast< float >( k ) + stepFrac;
		return HitGate( ageSteps, holdSteps, 1.0, clampedSustain, clampedRelease, envelope );// most recent matching hit wins
	}
	return 0.0f;
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< ChaserBlendPlugin >,
	"P6CB",                                                                                       // Plugin unique ID (4 chars) -- never change it, saved compositions reference it
	"P6 Chaser Blend",                                                                            // Plugin name (16 chars max, FFGL PluginInfoStruct) -- 15
	2,                                                                                             // API major version
	1,                                                                                             // API minor version
	4,                                                                                             // Plugin major version
	0,                                                                                             // Plugin minor version
	FF_MIXER,                                                                                      // Plugin type: two inputs -> Resolume's Blend Mode list, not the effects browser
	"Blend mode: chases the blend between the input below and this one across your Advanced Output slices", // Description
	"github.com/gregorkunc/resolume_plugin"                                                        // About
);

// A parameter with SetParamRange speaks REAL units with the host in both
// directions: Resolume shows the declared default, sends that same number to
// SetFloatParameter and expects GetFloatParameter to hand it back -- it does
// NOT send 0..1. Proven on this plugin's own saved compositions, which store
// Echoes as e.g. 1.18 (a normalised value never exceeds 1); the old
// Normalize/Denormalize pair therefore made every dragged Echoes 8x too long.
// Same pattern as ColorGrade's AddRangedParam; see the root CLAUDE.md.
void ChaserBlendPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

ChaserBlendPlugin::ChaserBlendPlugin()
{
	// Two inputs is what makes this a blend mode: Resolume lists a plugin
	// with MinInputs 2 under Blend Mode and not in the effects browser.
	// [0] = Dest (dry: below / effect input), [1] = Src (wet: this layer /
	// effect result).
	SetMinInputs( 2 );
	SetMaxInputs( 2 );

	// Hidden by Arena and driven by the opacity fader; see PT_OPACITY.
	SetParamInfo( PT_OPACITY, "Opacity", FF_TYPE_STANDARD, opacity );

	// Which editor project this instance reads. Entry 0 is always "Active
	// (editor)" = ChaserSequences.json, i.e. whichever project the editor has
	// open -- the behaviour every instance had before this existed, so an
	// untouched dropdown changes nothing.
	SetParamInfo( PT_PROJECT, "Project", FF_TYPE_OPTION, static_cast< float >( projectIndex ) );
	SetParamElements( PT_PROJECT, { "Active (editor)" }, { 0.0f }, false );
	// Skrit od 2026-12-08, kot pri Hybrid Constructs: vsaka instanca igra
	// projekt, ki je odprt v urejevalniku (ChaserSequences.json). Parameter
	// ostane na svojem indeksu, da se v shranjenih kompozicijah noben
	// kasnejsi parameter ne premakne; shranjena vrednost se prezre.
	SetParamVisibility( PT_PROJECT, false, false );

	// The built-in patterns the editor keeps up to date, in their own fixed
	// dropdown so they don't bury the handful of sequences the user actually
	// authored. "Off" hands control back to Sequence; anything else wins
	// over it. Also repopulated at runtime, since the pattern list follows
	// whatever the editor writes rather than being hard-coded here -- a
	// hard-coded list would silently stop matching the day one is renamed.
	SetParamInfo( PT_PATTERN, "Pattern", FF_TYPE_OPTION, static_cast< float >( patternIndex ) );
	SetParamElements( PT_PATTERN, { "Off" }, { 0.0f }, false );

	// Repopulated at runtime from the real sequence names (see
	// UpdateSequenceDropdownIfChanged). This placeholder is only what shows
	// if the sequence file is missing entirely.
	SetParamInfo( PT_SEQUENCE, "Sequence", FF_TYPE_OPTION, static_cast< float >( sequenceIndex ) );
	SetParamElements( PT_SEQUENCE, { kNoSequenceLabel }, { 0.0f }, false );

	SetParamInfo( PT_STEP, "Step", FF_TYPE_STANDARD, step );

	AddRangedParam( PT_ECHOES, "Echoes", echoes, kEchoesMin, kEchoesMax );

	SetParamInfo( PT_SUSTAIN, "Sustain", FF_TYPE_STANDARD, sustain );
	SetParamInfo( PT_RELEASE, "Release", FF_TYPE_STANDARD, release );

	// The final step's fade shape. "Linear" is Sustain/Release; the rest are
	// the curves authored in the editor, repopulated at runtime from the file
	// (UpdateEnvelopeDropdownIfChanged) like Sequence and Pattern.
	SetParamInfo( PT_ENVELOPE, "Envelope", FF_TYPE_OPTION, static_cast< float >( envelopeIndex ) );
	SetParamElements( PT_ENVELOPE, { kLinearEnvelopeLabel }, { 0.0f }, false );

	// Load BOTH files now, at construction, rather than waiting for the
	// first ProcessOpenGL call. Resolume only calls ProcessOpenGL while the
	// effect is actually rendering a frame, so loading there meant the
	// plugin knew about zero slices (and showed a "(none)" Sequence list)
	// from the moment it was added until something rendered -- which reads
	// as "the plugin does nothing at all." Must come after the
	// SetParamInfo/SetParamElements calls above, which the dropdown rebuild
	// depends on.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "ChaserBlend: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );

	status.Begin( "ChaserBlend", instanceId );
}

ChaserBlendPlugin::~ChaserBlendPlugin()
{
	// Paired with the creation log above: an instance that is created and
	// destroyed within the same instant never reached InitGL, which is what
	// the SDK does when a parameter setter returns FF_FAIL.
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "ChaserBlend: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

std::string ChaserBlendPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

// No longer static: which file this is depends on the Project dropdown. The
// reload below already reparses whenever the resolved path changes, so
// switching project takes effect within a frame with no extra machinery.
std::string ChaserBlendPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void ChaserBlendPlugin::ReloadScreensetupIfChanged()
{
	const std::string resolvedPath = ResolveScreensetupPath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	// When AdvancedOutput.xml is only a `presetFile` pointer, editing the
	// setup in Arena rewrites the *preset* and leaves the pointer alone --
	// so watching the pointer's mtime alone would never notice a change.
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

		lastGeometryPath = geometryPath;
		std::error_code geomEc;
		lastGeometryMTime = std::filesystem::last_write_time( lastGeometryPath, geomEc );

		// Razlog namesto dvoumnega števila: "loaded 0 slice(s)" je bil enak
		// za veljavno prazno steno, pokvarjen XML in manjkajoč preset.
		// Vedenje ostane isto (0 rezin), le v logu se loči.
		if( !parsed )
		{
			FFGLLog::LogToHost( ( "ChaserBlend: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the wet input passes through everywhere (plain crossfade)" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "ChaserBlend: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
			                      ") not found (or not valid XML) in " + dirs + " -- 0 slices, the wet input passes through everywhere (plain crossfade)" )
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

		std::string msg = "ChaserBlend: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath;
		if( compWidth > 0.0f && compHeight > 0.0f )
			msg += " (XML composition " + std::to_string( static_cast< int >( compWidth ) ) + "x" + std::to_string( static_cast< int >( compHeight ) ) + ")";
		FFGLLog::LogToHost( msg.c_str() );

		// Every slice, not just the count. "The plugin plays the old
		// positions" and "the plugin plays the right positions but the
		// sequence orders them oddly" look identical on screen and need
		// completely different fixes; the only way to tell them apart from
		// outside is to see the rectangles the plugin actually holds and
		// compare them against Arena. Logged only on an actual reparse, so
		// it costs nothing per frame.
		for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		{
			const SliceInfo& s = allSlicesFromFile[ i ];
			char             line[ 320 ];
			std::snprintf( line, sizeof( line ),
			               "ChaserBlend:   slice[%zu] '%s' centre(%.0f,%.0f) quad(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)",
			               i, s.sliceName.c_str(),
			               ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f,
			               ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f,
			               s.x0, s.y0, s.x1, s.y1, s.x2, s.y2, s.x3, s.y3 );
			FFGLLog::LogToHost( line );
		}
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		// The !xmlCheckedOnce half matters: without it, a file that was
		// never readable logged absolutely nothing, so a bad path was
		// indistinguishable from "loaded fine, just empty." That silence
		// is what made this hard to diagnose the first time around.
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "ChaserBlend: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

// cachedStepSets[ i ][ k ] = step k of cachedSequences[ i ] as a hash set.
// Rebuilt on every reparse (and on the clear when the file goes away), so it
// can never index a sequence list it wasn't built from.
void ChaserBlendPlugin::RebuildStepSets()
{
	cachedStepSets.clear();
	cachedStepSets.reserve( cachedSequences.size() );
	for( const ChaserSequence& sequence : cachedSequences )
	{
		std::vector< StepNameSet > steps;
		steps.reserve( sequence.steps.size() );
		for( const std::vector< std::string >& names : sequence.steps )
			steps.emplace_back( names.begin(), names.end() );
		cachedStepSets.push_back( std::move( steps ) );
	}
}

void ChaserBlendPlugin::ReloadSequenceFileIfChanged()
{
	const std::string resolvedPath = ResolveSequenceFilePath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	const bool needsReparse = ( resolvedPath != lastResolvedSequencePath ) ||
	                          ( fileReadable && ( !lastSequenceReadable || currentMTime != lastSequenceMTime ) );

	if( fileReadable && needsReparse )
	{
		const bool parsed = ParseSequenceFile( resolvedPath, cachedSequences, hiddenSliceNames, nullptr, &cachedEnvelopes );
		if( !parsed )
		{
			cachedSequences.clear();
			hiddenSliceNames.clear();
			cachedEnvelopes.clear();
		}
		lastSequenceMTime = currentMTime;
		RebuildStepSets();
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 ..."). Vedenje ostane isto kot pri prazni datoteki.
		if( parsed )
			FFGLLog::LogToHost( ( "ChaserBlend: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s) from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "ChaserBlend: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences or hidden list, playing All Slices" )
			                        .c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		cachedSequences.clear();
		hiddenSliceNames.clear();
		cachedEnvelopes.clear();
		RebuildStepSets();
		FFGLLog::LogToHost( ( "ChaserBlend: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

void ChaserBlendPlugin::UpdateSequenceDropdownIfChanged()
{
	// One file, two dropdowns. The generated patterns (L-R, PINGPONG, ...)
	// are regenerated by the editor on every save and would otherwise bury
	// the handful of sequences the user actually authored, which is exactly
	// what they asked to separate. The split is by the "generated" flag the
	// editor writes, not by name, so renaming a pattern can't break it.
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

	// A list holding only its placeholder is what a missing, half-written or
	// unparseable file looks like as well as a genuinely empty project. Neither
	// case may overwrite the remembered selection, or one bad read would
	// permanently reset Sequence/Pattern to the first entry even after the
	// file comes back.
	const bool haveUserSequences = !userNames.empty();
	const bool havePatterns      = !patternNames.empty();

	if( userNames.empty() )
		userNames.push_back( kNoSequenceLabel );

	// "Off" is always first and always means "use Sequence instead", so the
	// two dropdowns never fight over which one is playing.
	patternNames.insert( patternNames.begin(), "Off" );

	// raiseEvent=true so Resolume refreshes the option list immediately,
	// matching the real product's "changes to sequence names or their order
	// show up automatically in the plugin."
	if( userNames != lastDropdownNames )
	{
		std::vector< float > values( userNames.size() );
		for( size_t i = 0; i < userNames.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_SEQUENCE, userNames, values, true );
		lastDropdownNames = userNames;

		// Keep the selection pinned by NAME across a rebuild, not by raw
		// index, so reordering sequences in the editor doesn't silently swap
		// which one is playing.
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

void ChaserBlendPlugin::UpdateEnvelopeDropdownIfChanged()
{
	// "Linear" first, then the file's curves in file order, so dropdown entry
	// i is cachedEnvelopes[ i - 1 ] with no index map needed.
	std::vector< std::string > names;
	names.push_back( kLinearEnvelopeLabel );
	for( const ChaserEnvelope& envelope : cachedEnvelopes )
		names.push_back( envelope.name );

	// Same placeholder rule as Sequence/Pattern: a list holding only
	// "Linear" is also what a missing or half-written file looks like, and
	// must not overwrite the remembered curve, or one bad read would drop
	// every instance back to Linear for good.
	const bool haveEnvelopes = names.size() > 1;

	if( names != lastEnvelopeDropdownNames )
	{
		std::vector< float > values( names.size() );
		for( size_t i = 0; i < names.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_ENVELOPE, names, values, true );
		lastEnvelopeDropdownNames = names;

		// Pinned by NAME, searched from 1 so a curve the user happened to
		// call "Linear" still resolves to itself. Empty name = Linear.
		int newIndex = 0;
		if( !lastSelectedEnvelopeName.empty() )
		{
			for( size_t i = 1; i < names.size(); ++i )
			{
				if( names[ i ] == lastSelectedEnvelopeName )
				{
					newIndex = static_cast< int >( i );
					break;
				}
			}
		}
		envelopeIndex = newIndex;
		if( haveEnvelopes )
			lastSelectedEnvelopeName = newIndex > 0 ? names[ static_cast< size_t >( newIndex ) ] : std::string();
	}

	// Outside the rebuild check: the curve can stop resolving without the
	// names changing (and vice versa), and the call is a no-op when nothing
	// changed.
	UpdateFadeParamVisibility();
}

// Sustain and Release do nothing while a curve is selected, so they are
// hidden then and shown again on Linear -- a live slider that changes nothing
// reads as broken (the same reason Chaser hides Scaling). Keyed on what actually
// plays (SelectedEnvelope), not on the raw index, so a selection that doesn't
// resolve shows the controls that are really in effect. SetParamVisibility
// only flags a pending host event (FFGLPluginManager.cpp, no GL, no host
// call), which is why it is safe from inside a setter, including the default
// push instantiateGL makes before InitGL; it raises nothing when the state
// didn't change.
void ChaserBlendPlugin::UpdateFadeParamVisibility()
{
	const bool linear = SelectedEnvelope() == nullptr;
	SetParamVisibility( PT_SUSTAIN, linear, true );
	SetParamVisibility( PT_RELEASE, linear, true );
}

const ChaserEnvelope* ChaserBlendPlugin::SelectedEnvelope() const
{
	if( envelopeIndex > 0 && static_cast< size_t >( envelopeIndex - 1 ) < cachedEnvelopes.size() )
		return &cachedEnvelopes[ static_cast< size_t >( envelopeIndex - 1 ) ];
	return nullptr;
}

FFResult ChaserBlendPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "chaser_blend.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "chaser_blend.frag" );

	// Logged unconditionally (once per instance load, so it costs nothing).
	// Without it, an InitGL failure is completely invisible: Resolume just
	// silently never calls ProcessOpenGL, and quad.Initialise() in
	// particular reports nothing at all on failure.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "ChaserBlend: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "ChaserBlend: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "ChaserBlend: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// One RGBA32F texture, kMaxSlices wide and 3 rows tall, holding all
	// slice geometry and gates (see shaders/chaser_blend.frag for the
	// layout). Lives on texture unit 2: units 0 and 1 are the two inputs.
	// NEAREST filtering and texelFetch mean no interpolation ever touches
	// these values.
	glGenTextures( 1, &sliceDataTexture );
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( kMaxSlices ), 3, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );// hand the context back in its default state

	FFGLLog::LogToHost( "ChaserBlend: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult ChaserBlendPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "ChaserBlend: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	// Both reloads run before the input-texture check on purpose: keeping
	// the plugin's view of these files live must not depend on there being
	// a frame to draw.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	// A mixer needs both inputs. FF_FAIL (not a crash, not a guess at one
	// input) for anything less; the stoatworks mixers saw Arena keep passing
	// two inputs even over an empty layer below, so this is a guard only.
	if( pGL->numInputTextures < 2 || pGL->inputTextures[ 0 ] == nullptr || pGL->inputTextures[ 1 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& dryTexture = *pGL->inputTextures[ 0 ];// Dest: below / effect input
	const FFGLTextureStruct& wetTexture = *pGL->inputTextures[ 1 ];// Src: this layer / effect result

	// With sequences addressing slices by name, file order carries no
	// sequencing meaning, so there's no Sort Direction param. It still
	// matters for one thing: chaser_blend.frag's per-pixel test is first-match-
	// wins (see its own comment), so slices are sorted smallest-quad-first
	// here -- a slice nested inside a bigger one (e.g. three concentric
	// squares) is checked, and wins, before the bigger one that contains
	// it. Without this, whichever of the two happened to sit first in
	// Resolume's Advanced Output XML always won for every pixel in the
	// overlap, and the nested slice's own gate was never reachable no
	// matter which step activated it. Slices hidden in the editor are
	// filtered out here too, which is what makes them invisible to the hit
	// test as well as unlit.
	//
	// The hidden list is looked up through a hash set built here, not with a
	// linear find per slice: at 1024 slices against a long hidden list the
	// find alone was a measurable slice of the frame. string_view keys point
	// into hiddenSliceNames, which nothing modifies during this frame.
	const std::unordered_set< std::string_view > hidden( hiddenSliceNames.begin(), hiddenSliceNames.end() );
	std::vector< std::pair< float, const SliceInfo* > > byArea;
	byArea.reserve( allSlicesFromFile.size() );
	for( const SliceInfo& s : allSlicesFromFile )
	{
		if( hidden.count( s.sliceName ) == 0 )
			byArea.emplace_back( QuadArea( s ), &s );
	}
	// Past the texture's width the rest are dropped, in file order as before
	// -- but no longer silently: a slice missing from the wall with nothing in
	// the log looks exactly like a parser bug. Logged once per distinct
	// count, not once per frame.
	if( byArea.size() > kMaxSlices )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "ChaserBlend: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
			                      std::to_string( kMaxSlices ) + " (file order) are drawn -- the rest are dropped" )
			                        .c_str() );
		}
		byArea.resize( kMaxSlices );
	}
	else
	{
		lastTruncatedFrom = 0;
	}
	// Areas computed once per slice above instead of twice per comparison.
	std::stable_sort( byArea.begin(), byArea.end(),
	                   []( const auto& a, const auto& b ) { return a.first < b.first; } );
	std::vector< const SliceInfo* > visibleSlices;
	visibleSlices.reserve( byArea.size() );
	for( const auto& entry : byArea )
		visibleSlices.push_back( entry.second );

	const int totalSlots = static_cast< int >( visibleSlices.size() );

	// Rezine so naložene, a so vse skrite ("Hide all"): to mora izgledati,
	// kot da je skrita vsaka rezina posebej (vsak piksel "izven vseh rezin" =
	// dry), nikoli kot "nič naloženo", kjer shader da wet povsod (navaden
	// crossfade). Spodaj se zato naloži en stolpec, ki ga noben piksel ne
	// zadene (trik iz Random/Chaser). Prehod v log enkrat.
	const bool allSlicesHidden = totalSlots == 0 && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "ChaserBlend: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; the dry input shows everywhere" )
		                              .c_str()
		                        : ( allSlicesFromFile.empty() ? std::string( "ChaserBlend: no slices loaded any more (were all hidden)" )
		                                                      : std::string( "ChaserBlend: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}

	// ---- Resolve the selected sequence ----
	// Pattern wins whenever it isn't Off; that is the only interaction
	// between the two dropdowns, and it keeps "why is nothing I picked in
	// Sequence playing?" answerable by looking at one control.
	const ChaserSequence* chosen = nullptr;
	size_t                chosenSlot = 0;// index into cachedSequences / cachedStepSets
	if( patternIndex > 0 && static_cast< size_t >( patternIndex - 1 ) < patternSequenceIndices.size() )
	{
		chosenSlot = patternSequenceIndices[ static_cast< size_t >( patternIndex - 1 ) ];
		chosen     = &cachedSequences[ chosenSlot ];
	}
	else if( !userSequenceIndices.empty() )
	{
		int clampedIndex = std::min( std::max( sequenceIndex, 0 ), static_cast< int >( userSequenceIndices.size() ) - 1 );
		chosenSlot       = userSequenceIndices[ static_cast< size_t >( clampedIndex ) ];
		chosen           = &cachedSequences[ chosenSlot ];
	}
	// The same steps as hash sets (see StepNameSet). Always built alongside
	// cachedSequences; the size check only guards against that ever drifting.
	const std::vector< StepNameSet >* chosenSets =
	    ( chosen && chosenSlot < cachedStepSets.size() ) ? &cachedStepSets[ chosenSlot ] : nullptr;
	const int effectiveStepCount = chosen ? std::max( 1, static_cast< int >( chosen->steps.size() ) ) : 1;

	// ---- Step position: driven entirely by the Step param, which the user
	// animates with Resolume's own BPM Sync/Timeline/FFT. No internal clock. ----
	const double stepValue = FloorMod( static_cast< double >( step ) * effectiveStepCount, static_cast< double >( effectiveStepCount ) );
	const int    stepFloor = static_cast< int >( std::floor( stepValue ) );
	const float  stepFrac  = static_cast< float >( stepValue - stepFloor );

	// Echoes is fractional now (a slider), so the hold is a float number of
	// steps. The look-back window must cover the hold plus the one-step
	// Sustain/Release fade that follows it -- ceil(hold)+1 steps -- and is
	// capped at the sequence length so a look-back never wraps around and
	// re-matches the same slice from the previous cycle. At Echoes=0 this is
	// exactly 1, unchanged.
	const float holdSteps      = std::max( 0.0f, echoes );
	const int   windowLength   = std::min( static_cast< int >( std::ceil( holdSteps ) ) + 1, effectiveStepCount );
	const float clampedSustain = std::min( std::max( sustain, 0.0f ), 1.0f );
	const float clampedRelease = std::max( clampedSustain, std::min( std::max( release, 0.0f ), 1.0f ) );
	// nullptr = Linear: the Sustain/Release fade below, unchanged.
	const ChaserEnvelope* envelope = SelectedEnvelope();

	// The Sequence Editor's monitor: what this instance is playing, at most
	// once a second. Dropdown labels exactly as Resolume shows them.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "sequence", StatusWriter::Pick( lastDropdownNames, sequenceIndex ) );
		status.Add( "pattern", StatusWriter::Pick( lastPatternDropdownNames, patternIndex ) );
		status.Add( "envelope", StatusWriter::Pick( lastEnvelopeDropdownNames, envelopeIndex ) );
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

	// ---- Per-slice Echoes/Sustain/Release envelope ----
	// Echoes HOLDS a hit fully visible for that many extra steps, and only
	// then does the Sustain/Release fade play out over one final step --
	// "each step will remain visible for 4 steps instead of 1, before it
	// fades out". An earlier version instead stretched the whole envelope
	// across a (1+Echoes)-step window, which just made everything slower
	// and dimmer with no visible trail at all (reported as "Echoes 1 looks
	// like no echo whatsoever"); don't go back to that. A selected Envelope
	// replaces only that final step's Sustain/Release fade; the hold before
	// it is the same (see HitGate).

	std::vector< float > sliceOpacity( static_cast< size_t >( totalSlots ), 0.0f );
	for( int i = 0; i < totalSlots; ++i )
	{
		const std::string& sliceName = visibleSlices[ static_cast< size_t >( i ) ]->sliceName;

		// No sequence at all ("All Slices") lights every slice: the blend is
		// then "wet inside the wall, dry outside", never "nothing happens".
		float gate = 1.0f;
		if( chosenSets )
			gate = SliceGateAtStep( *chosenSets, sliceName, stepFloor, stepFrac, effectiveStepCount, windowLength,
			                        holdSteps, clampedSustain, clampedRelease, envelope );
		else if( chosen )
			gate = SliceGateAtStep( chosen->steps, sliceName, stepFloor, stepFrac, effectiveStepCount, windowLength,
			                        holdSteps, clampedSustain, clampedRelease, envelope );

		sliceOpacity[ static_cast< size_t >( i ) ] = gate;
	}

	// ---- Upload slice data into the RGBA32F texture (rows: v0/v1, v2/v3,
	// opacity) and draw ----
	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	if( totalSlots > 0 )
	{
		std::vector< float > rowVerts01( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowVerts23( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowOpacity( static_cast< size_t >( totalSlots ) * 4, 0.0f );
		for( int i = 0; i < totalSlots; ++i )
		{
			const SliceInfo& s = *visibleSlices[ static_cast< size_t >( i ) ];
			const size_t     o = static_cast< size_t >( i ) * 4;

			rowVerts01[ o + 0 ] = s.x0;
			rowVerts01[ o + 1 ] = s.y0;
			rowVerts01[ o + 2 ] = s.x1;
			rowVerts01[ o + 3 ] = s.y1;

			rowVerts23[ o + 0 ] = s.x2;
			rowVerts23[ o + 1 ] = s.y2;
			rowVerts23[ o + 2 ] = s.x3;
			rowVerts23[ o + 3 ] = s.y3;

			rowOpacity[ o + 0 ] = sliceOpacity[ static_cast< size_t >( i ) ];
		}

		glActiveTexture( GL_TEXTURE2 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts01.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts23.data() );
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, rowVerts01.data(), rowVerts23.data(), nullptr, totalSlots,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowOpacity.data() );
		glActiveTexture( GL_TEXTURE0 );
	}
	else if( allSlicesHidden )
	{
		// (Vse rezine skrite, glej allSlicesHidden zgoraj.) En 1 px
		// stolpec daleč izven platna z opacity 0: noben piksel ga ne zadene,
		// zato vsi dobijo dry, kot pri vsaki skriti rezini. Shader ostane
		// nespremenjen.
		const float offCanvas01[ 4 ] = { -10.0f, -10.0f, -9.0f, -10.0f };
		const float offCanvas23[ 4 ] = { -9.0f, -9.0f, -10.0f, -9.0f };
		const float nothing[ 4 ]     = { 0.0f, 0.0f, 0.0f, 0.0f };
		glActiveTexture( GL_TEXTURE2 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, offCanvas01 );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, 1, 1, GL_RGBA, GL_FLOAT, offCanvas23 );
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, offCanvas01, offCanvas23, nullptr, 1,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glActiveTexture( GL_TEXTURE0 );
	}
	else
	{
		// Nic nalozeno (SliceCount 0, passthrough): prazna mreza.
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, nullptr, nullptr, nullptr, 0,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
	}

	const float strength = BlendStrength( opacity );

	// Slice data on unit 2, bound for the draw whether or not anything was
	// uploaded (SliceCount 0 never reads it, but nothing is left dangling).
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glActiveTexture( GL_TEXTURE0 );

	{
		// The two inputs on units 0 and 1, with the SDK's scoped bindings
		// declared INTERLEAVED (activate 0, bind 0, activate 1, bind 1): each
		// one clears to 0 on exit rather than restoring, so this order is
		// what leaves both units unbound and unit 0 active afterwards. In
		// their own block so they have exited before unit 2 is cleaned up.
		ScopedSamplerActivation activateDry( 0 );
		Scoped2DTextureBinding  bindDry( dryTexture.Handle );
		ScopedSamplerActivation activateWet( 1 );
		Scoped2DTextureBinding  bindWet( wetTexture.Handle );

		shader.Set( "TextureDest", 0 );
		shader.Set( "TextureSrc", 1 );
		shader.Set( "SliceData", 2 );
		// Each input has its OWN MaxUV: Arena hands them over padded (1280x720
		// used of 1280x768 was measured), and the two can differ in size.
		// Applied once, in the fragment shader, per fetch.
		FFGLTexCoords maxUV = GetMaxGLTexCoords( dryTexture );
		shader.Set( "MaxUVDest", maxUV.s, maxUV.t );
		maxUV = GetMaxGLTexCoords( wetTexture );
		shader.Set( "MaxUVSrc", maxUV.s, maxUV.t );
		shader.Set( "CanvasSizePx", static_cast< float >( currentViewport.width ), static_cast< float >( currentViewport.height ) );
		// 0 naloženih rezin ostane SliceCount 0 = wet povsod; vse skrite pa 1
		// (stolpec zgoraj), torej dry povsod, kot pri vsaki skriti rezini.
		shader.Set( "SliceCount", allSlicesHidden ? 1 : totalSlots );
		shader.Set( "Strength", strength );

		if( !loggedRenderDiagnostics )
		{
			loggedRenderDiagnostics = true;
			char        buf[ 768 ];
			const bool  haveSlice = totalSlots > 0;
			const auto& s0        = haveSlice ? *visibleSlices[ 0 ] : SliceInfo{};
			std::snprintf( buf, sizeof( buf ),
			               "ChaserBlend: first render -- viewport %ux%u, dry %ux%u (hw %ux%u), wet %ux%u (hw %ux%u) | opacity %.3f strength %.3f | slices %d, uniformLoc SliceData=%d | sequence '%s' steps %d step=%.3f envelope '%s' | slice[0] '%s' v0(%.0f,%.0f) v2(%.0f,%.0f) gate %.2f",
			               currentViewport.width, currentViewport.height,
			               dryTexture.Width, dryTexture.Height, dryTexture.HardwareWidth, dryTexture.HardwareHeight,
			               wetTexture.Width, wetTexture.Height, wetTexture.HardwareWidth, wetTexture.HardwareHeight,
			               opacity, strength,
			               totalSlots,
			               shader.FindUniform( "SliceData" ),
			               chosen ? chosen->name.c_str() : "(none)", effectiveStepCount, step,
			               envelope ? envelope->name.c_str() : kLinearEnvelopeLabel,
			               haveSlice ? s0.sliceName.c_str() : "-",
			               s0.x0, s0.y0, s0.x2, s0.y2,
			               haveSlice ? sliceOpacity[ 0 ] : -1.0f );
			FFGLLog::LogToHost( buf );
		}

		sliceGrid.Bind( shader.GetGLID() );
		quad.Draw();
		sliceGrid.Unbind();
	}

	// Leave the context as we found it: unit 2 unbound, unit 0 active.
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult ChaserBlendPlugin::DeInitGL()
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

FFResult ChaserBlendPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	switch( dwIndex )
	{
	case PT_PROJECT:
		// Skrit parameter (glej konstruktor): vrednost iz starejse kompozicije,
		// ki je kazala na drug projekt, se namenoma prezre.
		break;
	case PT_OPACITY:
		opacity = std::min( std::max( value, 0.0f ), 1.0f );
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
	case PT_ENVELOPE:
		envelopeIndex = RoundToInt( value );
		// Remember the NAME, but only from a real list: picking from a
		// placeholder-only "Linear" (no file, or a bad read) must not forget
		// the curve the instance had.
		if( lastEnvelopeDropdownNames.size() > 1 && envelopeIndex >= 0 && envelopeIndex < static_cast< int >( lastEnvelopeDropdownNames.size() ) )
			lastSelectedEnvelopeName = envelopeIndex > 0 ? lastEnvelopeDropdownNames[ static_cast< size_t >( envelopeIndex ) ] : std::string();
		UpdateFadeParamVisibility();
		break;
	default:
	{
		// NEVER return FF_FAIL for an unknown index. The SDK's
		// instantiateGL (vendor/ffgl/source/lib/ffgl/FFGL.cpp:288-332)
		// pushes every parameter's default into a freshly built instance
		// *before* calling InitGL, and deletes the whole instance the
		// moment any setter returns FF_FAIL -- so a single unexpected
		// index silently means the effect is never initialised and never
		// renders, with nothing logged anywhere. Log and carry on instead.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "ChaserBlend: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}

	return FF_SUCCESS;
}

FFResult ChaserBlendPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	// Chaser has no text parameters, but the host may still address one
	// (e.g. a stale index from a composition saved by an older build).
	// Same reasoning as above: never fail, or the instance gets deleted.
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "ChaserBlend: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float ChaserBlendPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_OPACITY:
		return opacity;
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
	case PT_ENVELOPE:
		return static_cast< float >( envelopeIndex );
	}

	return 0.0f;
}
