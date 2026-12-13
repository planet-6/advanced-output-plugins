#include "RandomBlendPlugin.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace ffglex;

namespace
{
// Flat, group-free parameter list in panel order (no SetParamGroup, see
// ../Random). The visible part is Random's panel exactly, in Random's order,
// minus Scaling (see CLAUDE.md -> "Why no Scaling").
//
// PT_OPACITY is index 0 ON PURPOSE. Arena does not expose a mixer's FIRST
// parameter at all (measured by the stoatworks FFGL mixers on Arena 7.27.1
// Windows and 7.29 macOS), and it binds a mixer parameter NAMED "Opacity" to
// the layer's (here also the effect's) opacity fader. Opacity at 0 is right
// under either reading: hidden from the panel, driven by the fader.
//
// A brand-new plugin (ID P6RB): no saved compositions whose indices could
// shift. From here on: never reorder, append only.
constexpr unsigned int PT_OPACITY    = 0;
constexpr unsigned int PT_PROJECT    = 1;
constexpr unsigned int PT_VIEW       = 2;
constexpr unsigned int PT_MAX_SLICES = 3;
constexpr unsigned int PT_MODE       = 4;
constexpr unsigned int PT_NEXT       = 5;
constexpr unsigned int PT_SPEED      = 6;
constexpr unsigned int PT_ECHOES     = 7;
constexpr unsigned int PT_SUSTAIN    = 8;
constexpr unsigned int PT_RELEASE    = 9;
// Right after Release because it replaces Sustain/Release when it isn't
// Linear; last, so adding it moved nothing.
constexpr unsigned int PT_ENVELOPE   = 10;

// Mode: Auto reshuffles on its own every Speed interval (Next forces one
// early); Manual never reshuffles on its own -- every Next is one selection.
constexpr int kModeAuto   = 0;
constexpr int kModeManual = 1;

constexpr float kMaxSlicesMin = 1.0f;
// Was 7, the reference product's documented "a maximum of 7". Raised to 32
// in Phase C at the user's request: on a few-hundred-slice wall seven lit at
// once reads as almost nothing. The other half of the documented rule --
// never more than half of the available slices -- still applies at runtime,
// so a small wall behaves exactly as before.
constexpr float kMaxSlicesMax = 32.0f;
constexpr float kEchoesMin    = 0.0f;
// FF_TYPE_STANDARD slider, fractional, range 0-8 -- see Chaser's ChaserPlugin.cpp
// for why (FF_TYPE_INTEGER draws as an un-draggable -/+ stepper in Resolume).
constexpr float kEchoesMax    = 8.0f;

// Speed denormalizes to a reshuffle interval in seconds, inverted so a
// higher param value means faster.
constexpr float kIntervalMin = 0.1f;
constexpr float kIntervalMax = 4.0f;

// Width of the SliceData texture, one column per slice -- unrelated to the
// Max Slices param. 1024 since Phase C (was 256); same reasoning and
// GL_MAX_TEXTURE_SIZE headroom as Chaser's kMaxSlices. Slices past it are
// dropped and logged, see ProcessOpenGL.
constexpr size_t kMaxSlicesCap = 1024;
// The history is pruned by AGE every frame (anything past the fade window is
// gone for good), so this is only a backstop against a pathological input.
// It used to be the real limit, at 40 -- harmless while selections came only
// from the Speed timer (at most ~10 fit in any window), but Manual mode lets
// Next be hammered: 40 entries at a few presses a second would cut selections
// that were still fading. 4096 covers the longest window (4 s x 9) at over
// 100 presses a second.
constexpr size_t kHistoryCap   = 4096;

float Denormalize( float t, float lo, float hi )
{
	return lo + t * ( hi - lo );
}
int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}

// How far the wet input reaches into a fully lit slice, from the Opacity
// fader: doubled and clamped, so BOTH 50% (what the commercial product tells
// you to set for its blends) and 100% (every layer's and effect's default)
// give the full blend; below 50% it fades out to the bare dry input. Same
// function in ChaserBlend/BumperBlend/RandomBlend/MaskBlend -- see CLAUDE.md
// "Opacity" for why Resolume's own 50..100% "fade on to pure wet" is not
// copied, and what is unverified.
float BlendStrength( float opacity )
{
	return std::min( std::max( opacity * 2.0f, 0.0f ), 1.0f );
}

// Shoelace formula on the real (possibly rotated) quad -- never the bbox,
// same rule as everywhere else this repo does point-in-slice work. Used to
// order slices so a smaller one nested inside a bigger one (e.g. three
// concentric squares) is checked -- and wins -- before the bigger one in
// random_blend.frag's first-match-wins loop.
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

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (RANDOM_BLEND_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../RandomBlend.bundle/Contents/MacOS/RandomBlend -> .../RandomBlend.bundle/Contents/Resources).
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
	return RANDOM_BLEND_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "RandomBlend: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// Entry 0 of the View dropdown, always present: every slice minus the
// editor's hidden ones -- exactly what Random did before views existed.
const char kAllViewLabel[] = "All";

// Entry 0 of the Envelope dropdown, always present: the Sustain/Release fade
// exactly as before envelopes existed. Same as Chaser's.
const char kLinearEnvelopeLabel[] = "Linear";

// The gate of one selection, `age` seconds after the reshuffle that picked
// it: fully lit through the Echoes `hold`, then faded over one final
// `duration` (the reshuffle interval). With no envelope that fade is
// Sustain/Release exactly as before; with one it is the authored curve at
// t = 0..1 through that final interval, and 0 after it. Same function as
// Chaser's (in steps there) -- keep them in step. A free function so the test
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

// Opacity of every visible slice from the selection history, newest-first:
// a slice takes the gate of the most recent selection still inside the fade
// window that chose it, and 0 if none did. Each selection is gated by its OWN
// age, so overlapping selections fade independently -- which is what lets a
// burst of Manual Next presses stack up instead of cutting each other short.
//
// Walks the history once and looks each chosen name up, rather than walking
// the history once per slice with a linear name search: the same answer
// (newest matching selection wins), but at 1024 slices against a long Manual
// history the per-slice walk was the frame's dominant cost. A free function so
// the test harness can compare it with that per-slice reference directly.
std::vector< float > SelectionGates( const std::vector< const SliceInfo* >& visibleSlices,
                                     const std::deque< std::pair< std::vector< std::string >, std::chrono::steady_clock::time_point > >& history,
                                     std::chrono::steady_clock::time_point now, double holdSeconds, double durationSeconds,
                                     float clampedSustain, float clampedRelease, const ChaserEnvelope* envelope )
{
	const size_t         count = visibleSlices.size();
	std::vector< float > gates( count, 0.0f );
	if( count == 0 || history.empty() )
		return gates;

	// Name -> first slot, plus a chain to the next slot with the same name:
	// Arena allows duplicate slice names, and the old per-slice search lit
	// every slice carrying a chosen name, so this has to as well.
	std::unordered_map< std::string_view, int > firstSlot;
	std::vector< int >                          nextSameName( count, -1 );
	firstSlot.reserve( count );
	for( int i = static_cast< int >( count ) - 1; i >= 0; --i )
	{
		auto [ it, inserted ] = firstSlot.emplace( visibleSlices[ static_cast< size_t >( i ) ]->sliceName, i );
		if( !inserted )
		{
			nextSameName[ static_cast< size_t >( i ) ] = it->second;
			it->second                                 = i;
		}
	}

	const double         windowSeconds = holdSeconds + durationSeconds;
	std::vector< char >  decided( count, 0 );
	for( const auto& [ chosenNames, histTime ] : history )
	{
		const double age = std::chrono::duration< double >( now - histTime ).count();
		if( age > windowSeconds )
			break;// most-recent-first, so age only grows from here
		const float gate = HitGate( age, holdSeconds, durationSeconds, clampedSustain, clampedRelease, envelope );
		for( const std::string& name : chosenNames )
		{
			auto hit = firstSlot.find( name );
			if( hit == firstSlot.end() )
				continue;// picked from a slice list that has since changed
			for( int slot = hit->second; slot >= 0; slot = nextSameName[ static_cast< size_t >( slot ) ] )
			{
				if( decided[ static_cast< size_t >( slot ) ] )
					continue;// a newer selection already owns this slice
				decided[ static_cast< size_t >( slot ) ] = 1;
				gates[ static_cast< size_t >( slot ) ]   = gate;
			}
		}
	}
	return gates;
}

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< RandomBlendPlugin >,
	"P6RB",      // Plugin unique ID (4 chars) -- never change it, saved compositions reference it
	"P6 Random Blend", // Plugin name (16 chars max, FFGL PluginInfoStruct) -- 15
	2,                                                                                // API major version
	1,                                                                                // API minor version
	2,                                                                                // Plugin major version
	0,                                                                                // Plugin minor version
	FF_MIXER,   // Plugin type: two inputs -> Resolume's Blend Mode list, not the effects browser
	"Blend mode: random slices blend from the input below to this one, then fade back", // Description
	"github.com/gregorkunc/resolume_plugin"                                          // About
);

// A parameter with SetParamRange speaks REAL units with the host in both
// directions: Resolume shows the declared default, sends that same number to
// SetFloatParameter and expects GetFloatParameter to hand it back -- it does
// NOT send 0..1. Proven on the user's saved compositions, which store Echoes
// as e.g. 1.18 (a normalised value never exceeds 1); the old
// Normalize/Denormalize pair therefore made every dragged Echoes 8x too long.
// Same pattern as Chaser's and ColorGrade's AddRangedParam; see the root
// CLAUDE.md.
void RandomBlendPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

RandomBlendPlugin::RandomBlendPlugin()
{
	// Two inputs is what makes this a blend mode: Resolume lists a plugin
	// with MinInputs 2 under Blend Mode and not in the effects browser.
	// [0] = Dest (dry: below / effect input), [1] = Src (wet: this layer /
	// effect result).
	SetMinInputs( 2 );
	SetMaxInputs( 2 );

	// Hidden by Arena and driven by the opacity fader; see PT_OPACITY.
	SetParamInfo( PT_OPACITY, "Opacity", FF_TYPE_STANDARD, opacity );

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

	// Which part of that wall Random draws from. "All" is every slice minus
	// the hidden ones (the old behaviour); the rest are the editor's views,
	// repopulated at runtime from the file (UpdateViewDropdownIfChanged).
	SetParamInfo( PT_VIEW, "View", FF_TYPE_OPTION, static_cast< float >( viewIndex ) );
	SetParamElements( PT_VIEW, { kAllViewLabel }, { 0.0f }, false );

	// A slider, not FF_TYPE_INTEGER, for the same reason as Echoes: Resolume
	// draws an integer param as a -/+ stepper that can't be dragged. The raw
	// float is kept so the host's slider doesn't snap under the mouse; it is
	// rounded only where the shuffle consumes it.
	AddRangedParam( PT_MAX_SLICES, "Max Slices", maxSlices, kMaxSlicesMin, kMaxSlicesMax );

	// Auto = the old behaviour, a new selection every Speed interval. Manual =
	// still until Next. Two entries, so Resolume draws it as a segmented
	// switch rather than a dropdown.
	SetParamInfo( PT_MODE, "Mode", FF_TYPE_OPTION, static_cast< float >( mode ) );
	SetParamElements( PT_MODE, { "Auto", "Manual" }, { static_cast< float >( kModeAuto ), static_cast< float >( kModeManual ) }, false );

	// Momentary button, FF_TYPE_EVENT like Bumper's Next. In Manual it is the
	// only trigger; in Auto it forces a reshuffle now and restarts the Speed
	// timer, so mapping it to a beat (MIDI, a BPM-synced clip trigger) lands
	// selections on the beat with the timer only filling gaps. Speed and
	// every fade control stay visible in both modes on purpose: in Manual,
	// Speed is the length of each selection's fade, so nothing is Auto-only.
	SetParamInfof( PT_NEXT, "Next", FF_TYPE_EVENT );

	SetParamInfo( PT_SPEED, "Speed", FF_TYPE_STANDARD, speed );

	AddRangedParam( PT_ECHOES, "Echoes", echoes, kEchoesMin, kEchoesMax );

	SetParamInfo( PT_SUSTAIN, "Sustain", FF_TYPE_STANDARD, sustain );
	SetParamInfo( PT_RELEASE, "Release", FF_TYPE_STANDARD, release );

	// The fade's shape: "Linear" is Sustain/Release, the rest are curves
	// authored in the editor, repopulated at runtime -- same as Chaser.
	SetParamInfo( PT_ENVELOPE, "Envelope", FF_TYPE_OPTION, static_cast< float >( envelopeIndex ) );
	SetParamElements( PT_ENVELOPE, { kLinearEnvelopeLabel }, { 0.0f }, false );

	// Load the slice list now rather than on first render -- see
	// ../Chaser/src/ChaserPlugin.cpp for the bug this avoids.
	ReloadScreensetupIfChanged();
	ReloadHiddenSlicesIfChanged();

	FFGLLog::LogToHost( "Created Random blend" );

	status.Begin( "RandomBlend" );
}

RandomBlendPlugin::~RandomBlendPlugin()
{
}

std::string RandomBlendPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

// Not static any more: which file this instance reads depends on the Project
// dropdown. The reload below already reparses whenever the resolved path
// changes, so switching project takes effect within a frame.
std::string RandomBlendPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void RandomBlendPlugin::ReloadHiddenSlicesIfChanged()
{
	const std::string resolvedPath = ResolveSequenceFilePath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	const bool needsReparse = ( resolvedPath != lastResolvedSequencePath ) ||
	                          ( fileReadable && ( !lastSequenceReadable || currentMTime != lastSequenceMTime ) );

	if( fileReadable && needsReparse )
	{
		std::vector< ChaserSequence > ignoredSequences;
		const bool parsed = ParseSequenceFile( resolvedPath, ignoredSequences, hiddenSliceNames, &cachedViews, &cachedEnvelopes );
		if( !parsed )
		{
			hiddenSliceNames.clear();
			cachedViews.clear();
			cachedEnvelopes.clear();
		}
		lastSequenceMTime = currentMTime;
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 ..."). Vedenje ostane isto kot pri prazni datoteki.
		if( parsed )
			FFGLLog::LogToHost( ( "RandomBlend: " + std::to_string( hiddenSliceNames.size() ) + " hidden slice(s), " +
			                      std::to_string( cachedViews.size() ) + " view(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s) from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "RandomBlend: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no views, envelopes or hidden list (same as an empty file)" )
			                        .c_str() );
		UpdateViewDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		hiddenSliceNames.clear();
		cachedViews.clear();
		cachedEnvelopes.clear();
		UpdateViewDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

// "All" first, then the file's views in file order. Pinned by NAME, and a
// placeholder-only list never overwrites the remembered view -- the same rules
// as Chaser's Sequence dropdown, for the same reasons.
void RandomBlendPlugin::UpdateViewDropdownIfChanged()
{
	std::vector< std::string > names;
	names.push_back( kAllViewLabel );
	for( const ChaserView& view : cachedViews )
		names.push_back( view.name );
	const bool haveViews = names.size() > 1;

	if( names == lastViewDropdownNames )
		return;

	std::vector< float > values( names.size() );
	for( size_t i = 0; i < names.size(); ++i )
		values[ i ] = static_cast< float >( i );
	SetParamElements( PT_VIEW, names, values, true );
	lastViewDropdownNames = names;

	// Searched from 1 so a view named "All" still resolves to itself.
	int newIndex = 0;
	if( !lastSelectedViewName.empty() )
	{
		for( size_t i = 1; i < names.size(); ++i )
		{
			if( names[ i ] == lastSelectedViewName )
			{
				newIndex = static_cast< int >( i );
				break;
			}
		}
	}
	viewIndex = newIndex;
	if( haveViews )
		lastSelectedViewName = newIndex > 0 ? names[ static_cast< size_t >( newIndex ) ] : std::string();
}

const ChaserView* RandomBlendPlugin::SelectedView() const
{
	if( viewIndex > 0 && static_cast< size_t >( viewIndex - 1 ) < cachedViews.size() )
		return &cachedViews[ static_cast< size_t >( viewIndex - 1 ) ];
	return nullptr;
}

// Same as Chaser's: "Linear" first, then the file's curves in file order,
// pinned by NAME, and a placeholder-only list never overwrites the
// remembered curve.
void RandomBlendPlugin::UpdateEnvelopeDropdownIfChanged()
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
void RandomBlendPlugin::UpdateFadeParamVisibility()
{
	const bool linear = SelectedEnvelope() == nullptr;
	SetParamVisibility( PT_SUSTAIN, linear, true );
	SetParamVisibility( PT_RELEASE, linear, true );
}

const ChaserEnvelope* RandomBlendPlugin::SelectedEnvelope() const
{
	if( envelopeIndex > 0 && static_cast< size_t >( envelopeIndex - 1 ) < cachedEnvelopes.size() )
		return &cachedEnvelopes[ static_cast< size_t >( envelopeIndex - 1 ) ];
	return nullptr;
}

void RandomBlendPlugin::PushSelectionHistory( std::vector< std::string > chosen, std::chrono::steady_clock::time_point when )
{
	selectionHistory.emplace_front( std::move( chosen ), when );
	++selectionsMade;
	while( selectionHistory.size() > kHistoryCap )
		selectionHistory.pop_back();
}

void RandomBlendPlugin::ReloadScreensetupIfChanged()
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
			FFGLLog::LogToHost( ( "RandomBlend: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the wet input passes through everywhere (plain crossfade)" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "RandomBlend: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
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
		FFGLLog::LogToHost( ( "RandomBlend: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath ).c_str() );
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "RandomBlend: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

FFResult RandomBlendPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "random_blend.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "random_blend.frag" );

	// Enkrat ob nalaganju instance, kot v Wiper/Tiler/ChaserBlend: velikosti
	// shaderjev povedo, ali se je datoteka sploh prebrala (le dolžina vrstice
	// kGLSLVersion = datoteke ni), saj spodnji "InitGL FAILED" pove le, da
	// prevajanje ni uspelo.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "RandomBlend: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "RandomBlend: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "RandomBlend: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// Slice geometry/opacity travel in a texture, not uniform arrays -- see
	// ../Chaser/src/ChaserPlugin.cpp for the hardware limit that forced this.
	glGenTextures( 1, &sliceDataTexture );
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( kMaxSlicesCap ), 3, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	FFGLLog::LogToHost( "RandomBlend: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult RandomBlendPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	ReloadScreensetupIfChanged();
	ReloadHiddenSlicesIfChanged();

	// A mixer needs both inputs; FF_FAIL for anything less (a guard only --
	// Arena was seen to keep passing two even over an empty layer below).
	if( pGL->numInputTextures < 2 || pGL->inputTextures[ 0 ] == nullptr || pGL->inputTextures[ 1 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& dryTexture = *pGL->inputTextures[ 0 ];// Dest: below / effect input
	const FFGLTextureStruct& wetTexture = *pGL->inputTextures[ 1 ];// Src: this layer / effect result

	// Slices hidden in the editor are dropped entirely: never picked by the
	// shuffle, and excluded from the shader's hit test too. The rest are
	// sorted smallest-quad-first because random_blend.frag's per-pixel test is
	// first-match-wins: a slice nested inside a bigger one (e.g. three
	// concentric squares) must be checked, and win, before the bigger one
	// that contains it, or whichever sat first in the Advanced Output XML
	// owns every pixel of the overlap and the nested slice can never light.
	// Safe to reorder: the shuffle turns indices into slice NAMES at once and
	// selectionHistory holds only names, so nothing is keyed by slot index
	// across frames.
	//
	// A custom View replaces that filter instead of adding to it: its list
	// IS the set of slices visible in that view, as the editor authored it,
	// so hiddenSlices is not applied on top (the editor's hidden list belongs
	// to the implicit "All" view). Slices outside the view are dropped exactly
	// like hidden ones -- never picked, and out of the hit test, so a slice
	// underneath one the view leaves out becomes reachable.
	//
	// Both filters go through a hash set built here rather than a linear find
	// per slice: a view or hidden list can name hundreds of slices, and at
	// 1024 slices that find was a measurable part of the frame. string_view
	// keys point into the cached lists, which nothing changes this frame.
	const ChaserView*                            view = SelectedView();
	const std::unordered_set< std::string_view > filter = view ? std::unordered_set< std::string_view >( view->slices.begin(), view->slices.end() )
	                                                           : std::unordered_set< std::string_view >( hiddenSliceNames.begin(), hiddenSliceNames.end() );
	std::vector< std::pair< float, const SliceInfo* > > byArea;
	byArea.reserve( allSlicesFromFile.size() );
	for( const SliceInfo& s : allSlicesFromFile )
	{
		const bool listed = filter.count( s.sliceName ) != 0;
		if( view ? listed : !listed )
			byArea.emplace_back( QuadArea( s ), &s );
	}
	// A view naming none of the loaded slices (renamed in Arena, or authored
	// for another wall, or simply empty) leaves zero slices. That draws
	// NOTHING -- see the upload below for why it must not fall through to the
	// shader's "nothing loaded" passthrough. Said once in the log so a black
	// wall has an explanation.
	if( view && byArea.empty() && !allSlicesFromFile.empty() )
	{
		if( lastEmptyViewWarned != view->name )
		{
			lastEmptyViewWarned = view->name;
			FFGLLog::LogToHost( ( "RandomBlend: view '" + view->name + "' matches none of the loaded slices; nothing is drawn" ).c_str() );
		}
	}
	else
	{
		lastEmptyViewWarned.clear();
	}
	// Past the texture's width the rest are dropped in file order, and said
	// so once per distinct count -- a silent cut looks like a parser bug.
	if( byArea.size() > kMaxSlicesCap )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "RandomBlend: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
			                      std::to_string( kMaxSlicesCap ) + " (file order) are drawn -- the rest are dropped" )
			                        .c_str() );
		}
		byArea.resize( kMaxSlicesCap );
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
	const bool allSlicesHidden = !view && totalSlots == 0 && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "RandomBlend: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; the dry input shows everywhere" )
		                              .c_str()
		                        : ( view ? "RandomBlend: view '" + view->name + "' selected (left All with every slice hidden); " +
		                                             std::to_string( totalSlots ) + " slice(s) in it"
		                                       : allSlicesFromFile.empty() ? std::string( "RandomBlend: no slices loaded any more (were all hidden)" )
		                                                                   : std::string( "RandomBlend: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}
	const bool drawNothing = totalSlots == 0 && ( view || allSlicesHidden );

	// ---- New selections: a random count in [1, maxAllowed], then that many
	// distinct random slices. maxAllowed keeps the documented "half of the
	// available slices" rule; the old flat 7 is now the Max Slices range (up
	// to 32) instead of a second hard cap.
	const auto   now             = std::chrono::steady_clock::now();
	const double intervalSeconds = Denormalize( 1.0f - speed, kIntervalMin, kIntervalMax );

	auto pickSelection = [ & ]() {
		const int maxAllowed = std::max( 1, std::min( RoundToInt( maxSlices ), totalSlots / 2 ) );
		std::uniform_int_distribution< int > countDist( 1, maxAllowed );
		const int                            n = countDist( rng );

		std::vector< int > indices( static_cast< size_t >( totalSlots ) );
		std::iota( indices.begin(), indices.end(), 0 );
		std::shuffle( indices.begin(), indices.end(), rng );

		std::vector< std::string > chosen;
		for( int k = 0; k < n && k < totalSlots; ++k )
			chosen.push_back( visibleSlices[ static_cast< size_t >( indices[ static_cast< size_t >( k ) ] ) ]->sliceName );
		return chosen;
	};

	// Next presses since the last frame, in press order, each at its own
	// press time -- two presses inside one frame are two selections, and each
	// one's fade starts when it was pressed, not when the frame came round.
	// With nothing to pick from they are dropped rather than saved up, or a
	// view switch could release a burst of stale presses.
	if( totalSlots > 0 )
	{
		for( const auto pressTime : pendingNextPresses )
		{
			PushSelectionHistory( pickSelection(), pressTime );
			lastShuffleTime = pressTime;// Auto: the timer restarts from the press
		}
	}
	pendingNextPresses.clear();

	// Auto only: the periodic reshuffle. Manual never picks on its own.
	if( mode == kModeAuto && totalSlots > 0 && std::chrono::duration< double >( now - lastShuffleTime ).count() >= intervalSeconds )
	{
		PushSelectionHistory( pickSelection(), now );
		lastShuffleTime = now;
	}

	// ---- Echoes/Sustain/Release envelope over the reshuffle history ----
	// Echoes HOLDS a selection fully visible for that many extra reshuffle
	// intervals before Sustain/Release fade it over one final interval --
	// same semantics as Chaser/Bumper. A selected Envelope replaces only that
	// final fade, mapping its progress 0..1 through the curve (see HitGate).
	// In Manual the same interval is simply each selection's fade length.
	const double holdSeconds           = intervalSeconds * std::max( 0.0f, echoes );
	const double envelopeWindowSeconds = holdSeconds + intervalSeconds;
	const float  clampedSustain        = std::min( std::max( sustain, 0.0f ), 1.0f );
	const float  clampedRelease        = std::max( clampedSustain, std::min( std::max( release, 0.0f ), 1.0f ) );
	const ChaserEnvelope* envelope     = SelectedEnvelope();// nullptr = Linear

	// Selections past the window can never light anything again: drop them,
	// so the history is bounded by time rather than by a count that a burst
	// of Next presses could overrun (see kHistoryCap).
	while( !selectionHistory.empty() &&
	       std::chrono::duration< double >( now - selectionHistory.back().second ).count() > envelopeWindowSeconds )
		selectionHistory.pop_back();

	// The Sequence Editor's monitor, at most once a second. Random has no
	// sequence and no step: stepIndex counts the selections this instance has
	// made (it moves on every reshuffle or Next), "selected" is the size of
	// the newest selection still fading, 0 when the wall has gone dark.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "view", StatusWriter::Pick( lastViewDropdownNames, viewIndex ) );
		status.Add( "mode", mode == kModeManual ? "Manual" : "Auto" );
		status.Add( "envelope", StatusWriter::Pick( lastEnvelopeDropdownNames, envelopeIndex ) );
		status.Add( "stepIndex", selectionsMade );
		status.Add( "selected", selectionHistory.empty() ? 0 : static_cast< int >( selectionHistory.front().first.size() ) );
		status.Add( "slices", totalSlots );
		// Samo ko velja: monitor tako loči "0 rezin, ker so vse skrite" od
		// "0 rezin, nič naloženo".
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Commit();
	}

	const std::vector< float > sliceOpacity = SelectionGates( visibleSlices, selectionHistory, now, holdSeconds, intervalSeconds,
	                                                          clampedSustain, clampedRelease, envelope );

	// ---- Upload slice data into the RGBA32F texture and draw. Uniform
	// arrays were tried and hard-failed the hardware's 4096
	// fragment-uniform-component limit -- see ../Chaser/src/ChaserPlugin.cpp. ----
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
	else if( drawNothing )
	{
		// (Isto velja za "All" z vsemi rezinami skritimi, glej drawNothing.)
		// A custom view that matches no slice must draw NOTHING. With
		// SliceCount 0 the shader passes the whole clip through -- the right
		// failure mode when no slices loaded at all, and exactly the wrong one
		// here: picking an empty view mid-show would flash the full clip onto
		// the wall. So upload one column the shader can test against: a 1 px
		// quad far off the canvas at opacity 0. Every pixel misses it and takes
		// the ordinary "outside every slice" path (opacity 0); one that somehow
		// hit it would get opacity 0 too. Same trick as Outliner/Tiler (theirs
		// is an inside-out bounding box; random_blend.frag has no box row). No shader
		// change, so no remove/re-add needed for this.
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

	// Slice data on unit 2 for the draw (units 0 and 1 are the two inputs).
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glActiveTexture( GL_TEXTURE0 );

	{
		// Scoped bindings declared INTERLEAVED (activate 0, bind 0, activate 1,
		// bind 1): each clears to 0 on exit rather than restoring, so this
		// order leaves both units unbound and unit 0 active. Own block so they
		// have exited before unit 2 is cleaned up below.
		ScopedSamplerActivation activateDry( 0 );
		Scoped2DTextureBinding  bindDry( dryTexture.Handle );
		ScopedSamplerActivation activateWet( 1 );
		Scoped2DTextureBinding  bindWet( wetTexture.Handle );

		shader.Set( "TextureDest", 0 );
		shader.Set( "TextureSrc", 1 );
		shader.Set( "SliceData", 2 );
		// Each input has its OWN MaxUV (Arena pads them, and they can differ).
		FFGLTexCoords maxUV = GetMaxGLTexCoords( dryTexture );
		shader.Set( "MaxUVDest", maxUV.s, maxUV.t );
		maxUV = GetMaxGLTexCoords( wetTexture );
		shader.Set( "MaxUVSrc", maxUV.s, maxUV.t );
		shader.Set( "CanvasSizePx", static_cast< float >( currentViewport.width ), static_cast< float >( currentViewport.height ) );
		// "All" with nothing loaded keeps SliceCount 0, the shader's
		// all-wet fallback; an empty custom view (or "All" with every slice
		// hidden) tests one never-hit column, so every pixel is "outside every
		// slice" = dry.
		shader.Set( "SliceCount", drawNothing ? 1 : totalSlots );
		shader.Set( "Strength", strength );

		if( !loggedFirstRender )
		{
			loggedFirstRender = true;
			char buf[ 384 ];
			std::snprintf( buf, sizeof( buf ),
			               "RandomBlend: first render -- viewport %ux%u, dry %ux%u (hw %ux%u), wet %ux%u (hw %ux%u) | opacity %.3f strength %.3f | slices %d",
			               currentViewport.width, currentViewport.height,
			               dryTexture.Width, dryTexture.Height, dryTexture.HardwareWidth, dryTexture.HardwareHeight,
			               wetTexture.Width, wetTexture.Height, wetTexture.HardwareWidth, wetTexture.HardwareHeight,
			               opacity, strength, totalSlots );
			FFGLLog::LogToHost( buf );
		}

		sliceGrid.Bind( shader.GetGLID() );
		quad.Draw();
		sliceGrid.Unbind();
	}

	// Hand the context back in its default state: unit 2 unbound, unit 0 active.
	glActiveTexture( GL_TEXTURE2 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult RandomBlendPlugin::DeInitGL()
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

FFResult RandomBlendPlugin::SetFloatParameter( unsigned int dwIndex, float value )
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
		// Remember the NAME, but only from a real list: picking from a
		// placeholder-only "All" (no file, or a bad read) must not forget the
		// view the instance had.
		if( lastViewDropdownNames.size() > 1 && viewIndex >= 0 && viewIndex < static_cast< int >( lastViewDropdownNames.size() ) )
			lastSelectedViewName = viewIndex > 0 ? lastViewDropdownNames[ static_cast< size_t >( viewIndex ) ] : std::string();
		break;
	case PT_OPACITY:
		opacity = std::min( std::max( value, 0.0f ), 1.0f );
		break;
	case PT_MAX_SLICES:
		maxSlices = std::min( std::max( value, kMaxSlicesMin ), kMaxSlicesMax );
		break;
	case PT_MODE:
		mode = RoundToInt( value ) == kModeManual ? kModeManual : kModeAuto;
		break;
	case PT_NEXT:
		// Recorded, not acted on: picking needs the frame's filtered slice
		// list, which only ProcessOpenGL builds. The press time is kept so the
		// selection's fade starts at the press. Only the press edge counts --
		// the host sends 0 on release.
		if( value != 0.0f )
			pendingNextPresses.push_back( std::chrono::steady_clock::now() );
		break;
	case PT_SPEED:
		speed = value;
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
		// Same rule as View: only a real list may change the remembered name.
		if( lastEnvelopeDropdownNames.size() > 1 && envelopeIndex >= 0 && envelopeIndex < static_cast< int >( lastEnvelopeDropdownNames.size() ) )
			lastSelectedEnvelopeName = envelopeIndex > 0 ? lastEnvelopeDropdownNames[ static_cast< size_t >( envelopeIndex ) ] : std::string();
		UpdateFadeParamVisibility();
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the whole instance (and so never
		// calls InitGL) if any parameter setter fails.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "RandomBlend: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}

	return FF_SUCCESS;
}

float RandomBlendPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_VIEW:
		return static_cast< float >( viewIndex );
	case PT_OPACITY:
		return opacity;
	case PT_MAX_SLICES:
		return maxSlices;
	case PT_MODE:
		return static_cast< float >( mode );
	case PT_NEXT:
		return 0.0f;// momentary button, no persistent state
	case PT_SPEED:
		return speed;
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
