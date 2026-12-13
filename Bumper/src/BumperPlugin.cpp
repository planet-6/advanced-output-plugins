#include "BumperPlugin.h"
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
// Flat, group-free parameter list in panel order -- see
// ../Chaser/src/ChaserPlugin.cpp for why SetParamGroup is deliberately
// never called.
// Panel order IS parameter order in FFGL, so Pattern sits at index 1 next to
// Scaling, shifting everything after it -- same trade-off as Chaser, see
// Chaser/CLAUDE.md.
// Project comes FIRST: you pick the wall, then everything else about how it
// plays. Panel order IS parameter order in FFGL, so that shifts every index
// after it -- an instance in an older composition comes back one slot out of
// place and needs setting once. The user's call, over appending Project to the
// bottom of the panel where it doesn't belong.
constexpr unsigned int PT_PROJECT      = 0;
constexpr unsigned int PT_SCALING      = 1;
constexpr unsigned int PT_PATTERN      = 2;
constexpr unsigned int PT_SEQUENCE     = 3;
constexpr unsigned int PT_NEXT         = 4;
constexpr unsigned int PT_PREVIOUS     = 5;
constexpr unsigned int PT_BLAST        = 6;
constexpr unsigned int PT_BLAST_SPEED  = 7;
constexpr unsigned int PT_AUTO_RESET   = 8;
constexpr unsigned int PT_RESET_DELAY  = 9;
constexpr unsigned int PT_FADE_SPEED   = 10;
constexpr unsigned int PT_ECHOES       = 11;
constexpr unsigned int PT_SUSTAIN      = 12;
constexpr unsigned int PT_RELEASE      = 13;
// Right after Release because it replaces Sustain/Release when it isn't
// Linear -- and since Release was last, no existing index moves.
constexpr unsigned int PT_ENVELOPE     = 14;

constexpr float kEchoesMin = 0.0f;
// FF_TYPE_STANDARD slider, fractional, range 0-8 -- see Chaser's ChaserPlugin.cpp
// for why (FF_TYPE_INTEGER draws as an un-draggable -/+ stepper in Resolume).
constexpr float kEchoesMax = 8.0f;

constexpr float kBlastSpeedMin = 0.5f;// steps/sec while Blast is held
constexpr float kBlastSpeedMax = 20.0f;
constexpr float kResetDelayMin = 0.5f;// seconds of inactivity before Auto Reset
constexpr float kResetDelayMax = 10.0f;
// Fade Speed denormalizes to a per-step envelope duration; inverted so a
// higher param value means a faster (shorter) fade.
constexpr float kFadeDurationMin = 0.1f;
constexpr float kFadeDurationMax = 4.0f;

// Width of the SliceData texture, one column per slice. 1024 since Phase C
// (was 256); same reasoning and GL_MAX_TEXTURE_SIZE headroom as Chaser's
// kMaxSlices. Slices past it are dropped and logged, see ProcessOpenGL.
constexpr size_t kMaxSlices  = 1024;
// The step history is pruned by AGE every frame (anything older than the fade
// window can never light a slice again), so this is only a backstop against a
// pathological input. It used to be the real limit, at 40 -- and that cut
// fades short: Blast at 20 steps/s with Echoes 8 and the slowest Fade Speed
// keeps a 36 s window alive, i.e. ~720 live steps, and entry 41 onwards simply
// vanished mid-fade. 4096 covers that longest window at over 100 steps a
// second. Same fix as ../Random/ made for Manual Next.
constexpr size_t kHistoryCap = 4096;

float Denormalize( float t, float lo, float hi )
{
	return lo + t * ( hi - lo );
}
int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}
int FloorModInt( int a, int m )
{
	if( m <= 0 )
		return 0;
	int r = a % m;
	return r < 0 ? r + m : r;
}

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (BUMPER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Bumper.bundle/Contents/MacOS/Bumper -> .../Bumper.bundle/Contents/Resources).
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
	return BUMPER_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "Bumper: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// One step's slice names as a hash set, built once per sequence reparse
// (BumperPlugin::RebuildStepSets) -- same reason as Chaser's: the gate loop
// asks "is slice X in step N" for every slice against every history entry in
// the fade window, and a linear string scan of each step cost milliseconds a
// frame at 1024 slices.
using StepNameSet = std::unordered_set< std::string >;

bool StepContains( const std::vector< std::string >& names, const std::string& sliceName )
{
	return std::find( names.begin(), names.end(), sliceName ) != names.end();
}
bool StepContains( const StepNameSet& names, const std::string& sliceName )
{
	return names.count( sliceName ) != 0;
}

// Templated over the step type: the parsed name lists and the hash sets
// answer through the same membership rule. Same as Chaser's.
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
// bumper.frag's first-match-wins loop. Same as Chaser's.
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
// the wall instead of blacking it out. Same label and meaning as Chaser's.
const char kNoSequenceLabel[] = "All Slices";

// Entry 0 of the Envelope dropdown, always present: the Sustain/Release fade
// exactly as before envelopes existed. Same as Chaser's.
const char kLinearEnvelopeLabel[] = "Linear";

// The gate of one hit, `age` seconds after it fired: fully lit through the
// Echoes `hold`, then faded over one final `duration` (the Fade Speed step
// duration). With no envelope that fade is Sustain/Release exactly as before;
// with one it is the authored curve at t = 0..1 through that final duration,
// and 0 after it. Same function as Chaser's (in steps there) -- keep them in
// step. A free function so the test harness can drive it without GL.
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

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< BumperPlugin >,
	"BUMP",                                                                              // Plugin unique ID (max 4 chars)
	"Planet 6 Bumper",                                                                            // Plugin name (16 chars max, FFGL PluginInfoStruct)
	2,                                                                                    // API major version
	1,                                                                                    // API minor version
	2,                                                                                    // Plugin major version
	0,                                                                                    // Plugin minor version
	FF_EFFECT,                                                                            // Plugin type
	"Tap or blast through slice chase sequences by hand -- the percussive sibling of Chaser", // Description
	"github.com/gregorkunc/resolume_plugin"                                              // About
);

// A parameter with SetParamRange speaks REAL units with the host in both
// directions: Resolume shows the declared default, sends that same number to
// SetFloatParameter and expects GetFloatParameter to hand it back -- it does
// NOT send 0..1. Proven on the user's saved compositions, which store Echoes
// as e.g. 1.18 (a normalised value never exceeds 1); the old
// Normalize/Denormalize pair therefore made every dragged Echoes 8x too long.
// Same pattern as Chaser's and ColorGrade's AddRangedParam; see the root
// CLAUDE.md. Plain 0..1 sliders (Blast Speed, Reset Delay, Fade Speed) have no
// SetParamRange, so they really are normalised and keep their Denormalize.
void BumperPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

BumperPlugin::BumperPlugin()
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

	SetParamInfo( PT_SCALING, "Scaling", FF_TYPE_OPTION, static_cast< float >( scaling ) );
	SetParamElements( PT_SCALING, { "Mask", "Fill", "Stretch" }, { 0.0f, 1.0f, 2.0f }, false );
	// Mask cuts the clip to the slices where it already is; Fill and Stretch
	// re-project the WHOLE frame into every slice along its own axes (Fill
	// keeps the aspect and crops, Stretch ignores it) -- all in the shader,
	// see ScaledSample() there. Visible again since Phase D; it was hidden
	// (never removed, so no index moved) while Fill/Stretch did nothing.

	// The editor's built-in patterns, in their own dropdown so they don't
	// bury the sequences the user authored. "Off" hands control back to
	// Sequence; anything else wins over it. Repopulated at runtime.
	SetParamInfo( PT_PATTERN, "Pattern", FF_TYPE_OPTION, static_cast< float >( patternIndex ) );
	SetParamElements( PT_PATTERN, { "Off" }, { 0.0f }, false );

	SetParamInfo( PT_SEQUENCE, "Sequence", FF_TYPE_OPTION, static_cast< float >( sequenceIndex ) );
	SetParamElements( PT_SEQUENCE, { kNoSequenceLabel }, { 0.0f }, false );

	// Momentary buttons -- FF_TYPE_EVENT, mirroring the SDK's own pattern in
	// vendor/ffgl/source/plugins/Events/FFGLEvents.cpp:47,72-75.
	SetParamInfof( PT_NEXT, "Next", FF_TYPE_EVENT );
	SetParamInfof( PT_PREVIOUS, "Previous", FF_TYPE_EVENT );

	SetParamInfo( PT_BLAST, "Blast", FF_TYPE_BOOLEAN, blastHeld );
	SetParamInfo( PT_BLAST_SPEED, "Blast Speed", FF_TYPE_STANDARD, blastSpeed );
	SetParamInfo( PT_AUTO_RESET, "Auto Reset", FF_TYPE_BOOLEAN, autoReset );
	SetParamInfo( PT_RESET_DELAY, "Reset Delay", FF_TYPE_STANDARD, resetDelayParam );
	SetParamInfo( PT_FADE_SPEED, "Fade Speed", FF_TYPE_STANDARD, fadeSpeed );

	AddRangedParam( PT_ECHOES, "Echoes", echoes, kEchoesMin, kEchoesMax );

	SetParamInfo( PT_SUSTAIN, "Sustain", FF_TYPE_STANDARD, sustain );
	SetParamInfo( PT_RELEASE, "Release", FF_TYPE_STANDARD, release );

	// The fade's shape: "Linear" is Sustain/Release, the rest are curves
	// authored in the editor, repopulated at runtime -- same as Chaser.
	SetParamInfo( PT_ENVELOPE, "Envelope", FF_TYPE_OPTION, static_cast< float >( envelopeIndex ) );
	SetParamElements( PT_ENVELOPE, { kLinearEnvelopeLabel }, { 0.0f }, false );

	// Load both files now rather than on first render -- see
	// ../Chaser/src/ChaserPlugin.cpp for the bug this avoids.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	FFGLLog::LogToHost( "Created Bumper effect" );

	status.Begin( "Bumper" );
}

BumperPlugin::~BumperPlugin()
{
}

std::string BumperPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

// Not static any more: which file this instance reads depends on the Project
// dropdown. The reload below already reparses whenever the resolved path
// changes, so switching project takes effect within a frame.
std::string BumperPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void BumperPlugin::PushStepHistory( int stepIndex, std::chrono::steady_clock::time_point when )
{
	stepHistory.emplace_front( stepIndex, when );
	while( stepHistory.size() > kHistoryCap )
		stepHistory.pop_back();
}

void BumperPlugin::ReloadScreensetupIfChanged()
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
		// Obnašanje ostane isto (0 rezin -> klip gre skozi), le v logu se loči.
		if( !parsed )
		{
			FFGLLog::LogToHost( ( "Bumper: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through unmasked" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Bumper: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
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
		FFGLLog::LogToHost( ( "Bumper: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath ).c_str() );
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "Bumper: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

// cachedStepSets[ i ][ k ] = step k of cachedSequences[ i ] as a hash set.
// Rebuilt on every reparse and on the clear, so it always matches
// cachedSequences.
void BumperPlugin::RebuildStepSets()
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

void BumperPlugin::ReloadSequenceFileIfChanged()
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
		// oboje "loaded 0 sequence(s)"). Obnašanje ostane isto: brez
		// sekvence vse vidne rezine svetijo (gate 1).
		if( parsed )
			FFGLLog::LogToHost( ( "Bumper: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s) from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "Bumper: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences, envelopes or hidden list" )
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
		FFGLLog::LogToHost( ( "Bumper: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

void BumperPlugin::UpdateSequenceDropdownIfChanged()
{
	// One file, two dropdowns: the editor's generated patterns (L-R,
	// PINGPONG, ...) kept apart from the sequences the user authored, split
	// by the "generated" flag rather than by name so renaming can't break
	// it. Same arrangement as Chaser.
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
	patternNames.insert( patternNames.begin(), "Off" );

	if( userNames != lastDropdownNames )
	{
		std::vector< float > values( userNames.size() );
		for( size_t i = 0; i < userNames.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_SEQUENCE, userNames, values, true );
		lastDropdownNames = userNames;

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

// Same as Chaser's: "Linear" first, then the file's curves in file order,
// pinned by NAME, and a placeholder-only list never overwrites the
// remembered curve.
void BumperPlugin::UpdateEnvelopeDropdownIfChanged()
{
	std::vector< std::string > names;
	names.push_back( kLinearEnvelopeLabel );
	for( const ChaserEnvelope& envelope : cachedEnvelopes )
		names.push_back( envelope.name );
	const bool haveEnvelopes = names.size() > 1;

	if( names != lastEnvelopeDropdownNames )
	{
		std::vector< float > values( names.size() );
		for( size_t i = 0; i < names.size(); ++i )
			values[ i ] = static_cast< float >( i );
		SetParamElements( PT_ENVELOPE, names, values, true );
		lastEnvelopeDropdownNames = names;

		// Searched from 1 so a curve named "Linear" still resolves to itself.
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

	UpdateFadeParamVisibility();
}

// Sustain/Release are hidden while a curve is selected (they do nothing then)
// and shown on Linear. Safe from inside a setter: SetParamVisibility only
// flags a pending host event. See Chaser's for the full reasoning.
void BumperPlugin::UpdateFadeParamVisibility()
{
	const bool linear = SelectedEnvelope() == nullptr;
	SetParamVisibility( PT_SUSTAIN, linear, true );
	SetParamVisibility( PT_RELEASE, linear, true );
}

const ChaserEnvelope* BumperPlugin::SelectedEnvelope() const
{
	if( envelopeIndex > 0 && static_cast< size_t >( envelopeIndex - 1 ) < cachedEnvelopes.size() )
		return &cachedEnvelopes[ static_cast< size_t >( envelopeIndex - 1 ) ];
	return nullptr;
}

FFResult BumperPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "bumper.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "bumper.frag" );

	// Velikosti pred prevajanjem, kot v Wiper/Tiler: prazna ali okrnjena
	// shader datoteka se tako vidi v logu, preden pade compile.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Bumper: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Bumper: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Bumper: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// Slice geometry/opacity travel in a texture, not uniform arrays -- see
	// ../Chaser/src/ChaserPlugin.cpp for the hardware limit that forced this.
	glGenTextures( 1, &sliceDataTexture );
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( kMaxSlices ), 3, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	FFGLLog::LogToHost( "Bumper: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult BumperPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& inputTexture = *pGL->inputTextures[ 0 ];

	// Slices hidden in the editor are filtered out entirely, which removes
	// them from the shader's hit test as well as from the sequence. The rest
	// are sorted smallest-quad-first because bumper.frag's per-pixel test is
	// first-match-wins: a slice nested inside a bigger one (e.g. three
	// concentric squares) must be checked, and win, before the bigger one
	// that contains it, or the nested slice's own gate is never reachable.
	// Same as Chaser. Safe to reorder: nothing here is keyed by slot index
	// across frames -- stepHistory holds step indices and every gate is
	// recomputed from the slice NAME each frame.
	// Hidden names go through a hash set and each area is computed once --
	// both were per-frame costs that only showed at 1024 slices. Same as
	// Chaser's.
	const std::unordered_set< std::string_view > hidden( hiddenSliceNames.begin(), hiddenSliceNames.end() );
	std::vector< std::pair< float, const SliceInfo* > > byArea;
	byArea.reserve( allSlicesFromFile.size() );
	for( const SliceInfo& s : allSlicesFromFile )
	{
		if( hidden.count( s.sliceName ) == 0 )
			byArea.emplace_back( QuadArea( s ), &s );
	}
	// Rezine so naložene, a so vse skrite ("Hide all"): stena mora biti ČRNA.
	// Brez tega bi ostalo 0 rezin in shader bi šel v namerni "nič naloženo"
	// passthrough, torej bi "skrij vse" pokazal cel klip -- ravno obratno od
	// zahtevanega. Spodaj se zato naloži en stolpec, ki ga noben piksel ne
	// zadene (enak trik kot prazen View v Random). Prehod v log enkrat.
	const bool allSlicesHidden = byArea.empty() && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Bumper: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; the wall is drawn black" )
		                              .c_str()
		                        : ( allSlicesFromFile.empty() ? std::string( "Bumper: no slices loaded any more (were all hidden); the clip passes through" )
		                                                      : std::string( "Bumper: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}
	// Past the texture's width the rest are dropped in file order, and said
	// so once per distinct count -- a silent cut looks like a parser bug.
	if( byArea.size() > kMaxSlices )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "Bumper: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
			                      std::to_string( kMaxSlices ) + " (file order) are drawn -- the rest are dropped" )
			                        .c_str() );
		}
		byArea.resize( kMaxSlices );
	}
	else
	{
		lastTruncatedFrom = 0;
	}
	std::stable_sort( byArea.begin(), byArea.end(),
	                   []( const auto& a, const auto& b ) { return a.first < b.first; } );
	std::vector< const SliceInfo* > visibleSlices;
	visibleSlices.reserve( byArea.size() );
	for( const auto& entry : byArea )
		visibleSlices.push_back( entry.second );

	const int totalSlots = static_cast< int >( visibleSlices.size() );

	// Pattern wins whenever it isn't Off -- the only interaction between the
	// two dropdowns.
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
	// The same steps as hash sets; the size check only guards against the
	// two caches ever drifting apart.
	const std::vector< StepNameSet >* chosenSets =
	    ( chosen && chosenSlot < cachedStepSets.size() ) ? &cachedStepSets[ chosenSlot ] : nullptr;
	const int effectiveStepCount = chosen ? std::max( 1, static_cast< int >( chosen->steps.size() ) ) : 1;

	// ---- Transport: Auto Reset + Blast auto-advance. Next/Previous fire
	// directly in SetFloatParameter. ----
	const auto now = std::chrono::steady_clock::now();

	if( autoReset )
	{
		const double idleSeconds       = std::chrono::duration< double >( now - lastAdvanceTime ).count();
		const double resetDelaySeconds = Denormalize( resetDelayParam, kResetDelayMin, kResetDelayMax );
		if( idleSeconds >= resetDelaySeconds && FloorModInt( currentStepIndex, effectiveStepCount ) != 0 )
		{
			currentStepIndex = 0;
			lastAdvanceTime  = now;
			PushStepHistory( 0, now );
		}
	}

	if( blastHeld )
	{
		const double sinceLast      = std::chrono::duration< double >( now - lastAdvanceTime ).count();
		const double blastIntervalS = 1.0 / static_cast< double >( std::max( 0.1f, Denormalize( blastSpeed, kBlastSpeedMin, kBlastSpeedMax ) ) );
		if( sinceLast >= blastIntervalS )
		{
			currentStepIndex += 1;
			lastAdvanceTime = now;
			PushStepHistory( currentStepIndex, now );
		}
	}

	// The Sequence Editor's monitor, at most once a second. No "step": there
	// is no Step parameter here, the position is the transport's own.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "sequence", StatusWriter::Pick( lastDropdownNames, sequenceIndex ) );
		status.Add( "pattern", StatusWriter::Pick( lastPatternDropdownNames, patternIndex ) );
		status.Add( "envelope", StatusWriter::Pick( lastEnvelopeDropdownNames, envelopeIndex ) );
		status.Add( "stepIndex", chosen ? FloorModInt( currentStepIndex, effectiveStepCount ) : 0 );
		status.Add( "stepCount", chosen ? effectiveStepCount : 0 );
		status.Add( "slices", totalSlots );
		// Samo ko velja: monitor tako loči "0 rezin, ker so vse skrite" od
		// "0 rezin, nič naloženo".
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Commit();
	}

	// ---- Fade Speed -> envelope duration; same Sustain/Release curve as
	// Chaser but driven by real elapsed time from stepHistory, since there
	// is no continuous Step parameter here. ----
	// Echoes HOLDS a hit fully visible for that many extra step-durations,
	// and only then does Sustain/Release fade it out over one final
	// step-duration -- same semantics as Chaser (see ChaserPlugin.cpp for
	// why stretching one envelope across the whole window is wrong). A
	// selected Envelope replaces only that final fade, mapping its progress
	// 0..1 through the curve; the hold before it is unchanged (see HitGate).
	const double fadeStepDurationSeconds = Denormalize( 1.0f - fadeSpeed, kFadeDurationMin, kFadeDurationMax );
	const double holdSeconds             = fadeStepDurationSeconds * std::max( 0.0f, echoes );
	const double envelopeWindowSeconds   = holdSeconds + fadeStepDurationSeconds;
	const float  clampedSustain          = std::min( std::max( sustain, 0.0f ), 1.0f );
	const float  clampedRelease          = std::max( clampedSustain, std::min( std::max( release, 0.0f ), 1.0f ) );
	const ChaserEnvelope* envelope       = SelectedEnvelope();// nullptr = Linear

	// Steps past the window can never light anything again: drop them, so the
	// history is bounded by time rather than by a count that a fast Blast or a
	// hammered Next could overrun (see kHistoryCap). Most-recent-first, so the
	// expired ones are all at the back. Corollary, as in Random: shortening
	// the window (Fade Speed up, Echoes down) and lengthening it again does not
	// bring back steps that fell out in between.
	while( !stepHistory.empty() &&
	       std::chrono::duration< double >( now - stepHistory.back().second ).count() > envelopeWindowSeconds )
		stepHistory.pop_back();

	// Only the NEWEST entry for each distinct (wrapped) step can ever be the
	// hit: a slice in step s matches s's newest entry before any older one.
	// So the per-slice walk below runs over at most one entry per sequence
	// step, not over every live entry -- which matters now that the history is
	// no longer capped at 40. Measured at 1024 slices with 720 live steps and a
	// one-slice-per-step chase (so ~1000 slices are in no step and walk every
	// entry): 61 ms a frame for the whole-history walk as the plugin is built
	// today (no optimisation flags; 2.9 ms at -O2), 1.2 ms deduplicated
	// (0.07 ms). Same answer as walking the whole history -- the scratch test
	// checks it against the old walk over 150 random histories.
	std::vector< std::pair< int, double > > liveSteps;// (wrapped step, age), most-recent-first
	if( chosen )
	{
		std::vector< char > seen( static_cast< size_t >( effectiveStepCount ), 0 );
		for( const auto& [ histStep, histTime ] : stepHistory )
		{
			const int stepToCheck = FloorModInt( histStep, effectiveStepCount );
			if( seen[ static_cast< size_t >( stepToCheck ) ] )
				continue;
			seen[ static_cast< size_t >( stepToCheck ) ] = 1;
			liveSteps.emplace_back( stepToCheck, std::chrono::duration< double >( now - histTime ).count() );
			if( liveSteps.size() == static_cast< size_t >( effectiveStepCount ) )
				break;// every step already has its newest entry
		}
	}

	std::vector< float > sliceOpacity( static_cast< size_t >( totalSlots ), 0.0f );
	for( int i = 0; i < totalSlots; ++i )
	{
		const std::string& sliceName = visibleSlices[ static_cast< size_t >( i ) ]->sliceName;

		// No sequence at all ("All Slices") lights every slice: the effect is
		// then a plain wall mask, never a black wall. Only then -- with a
		// sequence chosen the wall stays black until the first Next, which is
		// the percussive point of Bumper.
		float gate = chosen ? 0.0f : 1.0f;
		if( chosen )
		{
			for( const auto& [ stepToCheck, age ] : liveSteps )
			{
				const bool active = chosenSets ? IsSliceActiveInStep( *chosenSets, stepToCheck, sliceName )
				                               : IsSliceActiveInStep( chosen->steps, stepToCheck, sliceName );
				if( !active )
					continue;

				gate = HitGate( age, holdSeconds, fadeStepDurationSeconds, clampedSustain, clampedRelease, envelope );
				break;// most recent matching hit wins
			}
		}

		sliceOpacity[ static_cast< size_t >( i ) ] = gate;
	}

	// ---- Upload slice data into the RGBA32F texture and draw. Uniform
	// arrays were tried and hard-failed the hardware's 4096
	// fragment-uniform-component limit -- see ChaserPlugin.cpp. ----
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

		glActiveTexture( GL_TEXTURE1 );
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
		// Vse rezine skrite: en 1 px stolpec daleč izven platna z opacity 0.
		// Noben piksel ga ne zadene, zato vsi gredo po običajni poti "izven
		// vseh rezin" (opacity 0) in stena je črna, ne passthrough. Kopija
		// trika iz Random (prazen View); shader ostane nespremenjen.
		const float offCanvas01[ 4 ] = { -10.0f, -10.0f, -9.0f, -10.0f };
		const float offCanvas23[ 4 ] = { -9.0f, -9.0f, -10.0f, -9.0f };
		const float nothing[ 4 ]     = { 0.0f, 0.0f, 0.0f, 0.0f };
		glActiveTexture( GL_TEXTURE1 );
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

	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding  textureBinding( inputTexture.Handle );

	shader.Set( "InputTexture", 0 );
	shader.Set( "SliceData", 1 );
	FFGLTexCoords maxUV = GetMaxGLTexCoords( inputTexture );
	shader.Set( "MaxUV", maxUV.s, maxUV.t );
	shader.Set( "CanvasSizePx", static_cast< float >( currentViewport.width ), static_cast< float >( currentViewport.height ) );
	// 0 rezin naloženih ostane SliceCount 0 = shaderjev passthrough; vse
	// skrite pa 1 (stolpec zgoraj), torej črno.
	shader.Set( "SliceCount", allSlicesHidden ? 1 : totalSlots );
	shader.Set( "Scaling", std::min( std::max( scaling, 0 ), 2 ) );

	sliceGrid.Bind( shader.GetGLID() );
	quad.Draw();
	sliceGrid.Unbind();

	// Hand the context back in its default state.
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult BumperPlugin::DeInitGL()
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

FFResult BumperPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	switch( dwIndex )
	{
	case PT_PROJECT:
		// Skrit parameter (glej konstruktor): vrednost iz starejse kompozicije,
		// ki je kazala na drug projekt, se namenoma prezre.
		break;
	case PT_SCALING:
		scaling = RoundToInt( value );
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
	case PT_NEXT:
		if( value != 0.0f )
		{
			currentStepIndex += 1;
			lastAdvanceTime = std::chrono::steady_clock::now();
			PushStepHistory( currentStepIndex, lastAdvanceTime );
		}
		break;
	case PT_PREVIOUS:
		if( value != 0.0f )
		{
			currentStepIndex -= 1;
			lastAdvanceTime = std::chrono::steady_clock::now();
			PushStepHistory( currentStepIndex, lastAdvanceTime );
		}
		break;
	case PT_BLAST:
		blastHeld = value != 0.0f;
		break;
	case PT_BLAST_SPEED:
		blastSpeed = value;
		break;
	case PT_AUTO_RESET:
		autoReset = value != 0.0f;
		break;
	case PT_RESET_DELAY:
		resetDelayParam = value;
		break;
	case PT_FADE_SPEED:
		fadeSpeed = value;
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
		// placeholder-only "Linear" must not forget the instance's curve.
		if( lastEnvelopeDropdownNames.size() > 1 && envelopeIndex >= 0 && envelopeIndex < static_cast< int >( lastEnvelopeDropdownNames.size() ) )
			lastSelectedEnvelopeName = envelopeIndex > 0 ? lastEnvelopeDropdownNames[ static_cast< size_t >( envelopeIndex ) ] : std::string();
		UpdateFadeParamVisibility();
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the whole instance (and so never
		// calls InitGL) if any parameter setter fails -- see
		// ../Chaser/src/ChaserPlugin.cpp.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Bumper: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}

	return FF_SUCCESS;
}

float BumperPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_SCALING:
		return static_cast< float >( scaling );
	case PT_PATTERN:
		return static_cast< float >( patternIndex );
	case PT_SEQUENCE:
		return static_cast< float >( sequenceIndex );
	case PT_NEXT:
	case PT_PREVIOUS:
		return 0.0f;// momentary buttons carry no persistent state
	case PT_BLAST:
		return blastHeld ? 1.0f : 0.0f;
	case PT_BLAST_SPEED:
		return blastSpeed;
	case PT_AUTO_RESET:
		return autoReset ? 1.0f : 0.0f;
	case PT_RESET_DELAY:
		return resetDelayParam;
	case PT_FADE_SPEED:
		return fadeSpeed;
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
