#include "WiperPlugin.h"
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
// anywhere, same convention as every sibling (groups render as collapsed
// sections the user has to click open). Panel order IS parameter order in
// FFGL, so these indices are what a saved composition stores: never reorder
// or insert in the middle once the user has saved a composition with Wiper in
// it -- append instead.
//
// No Scaling: only Mask exists anywhere in this repo (Chaser's Scaling is a
// hidden placeholder for exactly that reason), so Wiper doesn't carry one.
constexpr unsigned int PT_PROJECT       = 0;
constexpr unsigned int PT_PATTERN       = 1;
constexpr unsigned int PT_SEQUENCE      = 2;
constexpr unsigned int PT_STEP          = 3;
constexpr unsigned int PT_MODE          = 4;
constexpr unsigned int PT_NEXT          = 5;
constexpr unsigned int PT_SPEED         = 6;
constexpr unsigned int PT_LENGTH        = 7;
constexpr unsigned int PT_OVERLAP       = 8;
constexpr unsigned int PT_LOOPS         = 9;
constexpr unsigned int PT_ENVELOPE      = 10;
constexpr unsigned int PT_FLIP          = 11;
constexpr unsigned int PT_ODD_EVEN      = 12;
constexpr unsigned int PT_SWAP          = 13;
constexpr unsigned int PT_SHOW_ORIGINAL = 14;

constexpr int kModeAuto   = 0;
constexpr int kModeManual = 1;

// Manual wipe duration in seconds. Narrow on purpose: a Resolume parameter is
// dragged, not typed, and every useful hit lives between a snap (0.05 s) and a
// slow sweep (5 s) -- a wider range only buys a coarser mouse.
constexpr float kSpeedMin = 0.05f;
constexpr float kSpeedMax = 5.0f;
constexpr float kLoopsMin = 1.0f;
constexpr float kLoopsMax = 8.0f;

// One column per slice in the SliceData texture; same cap as Chaser.
constexpr size_t kMaxSlices = 1024;
constexpr int    kDataRows  = 5;

int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (WIPER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Wiper.bundle/Contents/MacOS/Wiper -> .../Wiper.bundle/Contents/Resources).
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
	return WIPER_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "Wiper: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

using StepNameSet = std::unordered_set< std::string >;

// Shoelace on the real quad, never the bbox -- slices upload smallest first so
// the shader's first-match-wins hit test lets a nested slice win inside itself
// (root CLAUDE.md).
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

// No sequence = every slice is wiped on every step (one step holding the whole
// wall), the same meaning "All Slices" has in every sibling.
const char kNoSequenceLabel[]     = "All Slices";
const char kLinearEnvelopeLabel[] = "Linear";
}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< WiperPlugin >,
	"P6WP",           // Plugin unique ID (4 chars) -- never change it, saved compositions reference it
	"Planet 6 Wiper", // Plugin name (16 chars max, FFGL PluginInfoStruct)
	2,                // API major version
	1,                // API minor version
	1,                // Plugin major version
	0,                // Plugin minor version
	FF_EFFECT,        // Plugin type
	"Sweeps a gradient wipe across the slices of each sequence step, each slice along its own axes",
	"github.com/gregorkunc/resolume_plugin" );

// A parameter with SetParamRange speaks REAL units with the host in both
// directions (root CLAUDE.md). Same pattern as ColorGrade and the siblings.
void WiperPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
{
	SetParamInfo( index, name, FF_TYPE_STANDARD, defaultValue );
	if( defaultValue < 0.0f || defaultValue > 1.0f )
	{
		ParamInfo* info = FindParamInfo( index );
		if( info != nullptr )
			info->defaultFloatVal = defaultValue;
	}
	SetParamRange( index, lo, hi );
}

WiperPlugin::WiperPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	SetParamInfo( PT_PROJECT, "Project", FF_TYPE_OPTION, static_cast< float >( projectIndex ) );
	SetParamElements( PT_PROJECT, { "Active (editor)" }, { 0.0f }, false );
	// Skrit od 2026-12-08, kot pri Hybrid Constructs: vsaka instanca igra
	// projekt, ki je odprt v urejevalniku (ChaserSequences.json). Parameter
	// ostane na svojem indeksu, da se v shranjenih kompozicijah noben
	// kasnejsi parameter ne premakne; shranjena vrednost se prezre.
	SetParamVisibility( PT_PROJECT, false, false );

	SetParamInfo( PT_PATTERN, "Pattern", FF_TYPE_OPTION, static_cast< float >( patternIndex ) );
	SetParamElements( PT_PATTERN, { "Off" }, { 0.0f }, false );

	SetParamInfo( PT_SEQUENCE, "Sequence", FF_TYPE_OPTION, static_cast< float >( sequenceIndex ) );
	SetParamElements( PT_SEQUENCE, { kNoSequenceLabel }, { 0.0f }, false );

	// Externally driven, exactly like Chaser's: bind it to BPM Sync / Timeline
	// / FFT in Resolume. No internal clock in Auto mode.
	SetParamInfo( PT_STEP, "Step", FF_TYPE_STANDARD, step );

	SetParamInfo( PT_MODE, "Mode", FF_TYPE_OPTION, static_cast< float >( mode ) );
	SetParamElements( PT_MODE, { "Auto", "Manual" }, { 0.0f, 1.0f }, false );

	// Momentary button, Bumper's pattern (FF_TYPE_EVENT, act on non-zero).
	SetParamInfof( PT_NEXT, "Next", FF_TYPE_EVENT );

	AddRangedParam( PT_SPEED, "Speed", speedSeconds, kSpeedMin, kSpeedMax );
	SetParamInfo( PT_LENGTH, "Length", FF_TYPE_STANDARD, length );
	SetParamInfo( PT_OVERLAP, "Overlap", FF_TYPE_STANDARD, overlap );
	// A slider, not FF_TYPE_INTEGER: Resolume draws an integer as an
	// un-draggable -/+ stepper (the Echoes lesson). Rounded where consumed.
	AddRangedParam( PT_LOOPS, "Loops", loops, kLoopsMin, kLoopsMax );

	SetParamInfo( PT_ENVELOPE, "Envelope", FF_TYPE_OPTION, static_cast< float >( envelopeIndex ) );
	SetParamElements( PT_ENVELOPE, { kLinearEnvelopeLabel }, { 0.0f }, false );

	SetParamInfo( PT_FLIP, "Flip Direction", FF_TYPE_BOOLEAN, flipDirection );
	SetParamInfo( PT_ODD_EVEN, "Odd/Even", FF_TYPE_BOOLEAN, oddEven );
	SetParamInfo( PT_SWAP, "Swap Directions", FF_TYPE_BOOLEAN, swapDirections );
	SetParamInfo( PT_SHOW_ORIGINAL, "Show Original", FF_TYPE_BOOLEAN, showOriginal );

	UpdateModeParamVisibility();

	// Both files load NOW, not on the first rendered frame (Chaser/CLAUDE.md:
	// "Both files must load in the CONSTRUCTOR"). After the SetParamInfo calls
	// above, which the dropdown rebuilds depend on.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Wiper: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );

	status.Begin( "Wiper", instanceId );
}

WiperPlugin::~WiperPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Wiper: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

double WiperPlugin::NowSeconds() const
{
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - clockOrigin ).count();
}

std::string WiperPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

std::string WiperPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void WiperPlugin::ReloadScreensetupIfChanged()
{
	const std::string resolvedPath = ResolveScreensetupPath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	// Watch the presetFile target too: editing a named setup in Arena rewrites
	// the preset and leaves AdvancedOutput.xml alone (root CLAUDE.md).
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
			FFGLLog::LogToHost( ( "Wiper: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through unmasked" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Wiper: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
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

		std::string msg = "Wiper: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath;
		if( compWidth > 0.0f && compHeight > 0.0f )
			msg += " (XML composition " + std::to_string( static_cast< int >( compWidth ) ) + "x" + std::to_string( static_cast< int >( compHeight ) ) + ")";
		FFGLLog::LogToHost( msg.c_str() );

		// Every slice, with the direction Auto resolves to: "the wipe runs the
		// wrong way" is otherwise indistinguishable from a Y mirror or a wrong
		// directions entry from outside.
		for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		{
			const SliceInfo& s       = allSlicesFromFile[ i ];
			const float      xs[ 4 ] = { s.x0, s.x1, s.x2, s.x3 };
			const float      ys[ 4 ] = { s.y0, s.y1, s.y2, s.y3 };
			float            w = 0.0f, h = 0.0f;
			wipe::SliceExtent( xs, ys, w, h );
			char line[ 360 ];
			std::snprintf( line, sizeof( line ),
			               "Wiper:   slice[%zu] '%s' centre(%.0f,%.0f) quad(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f) local %.0fx%.0f",
			               i, s.sliceName.c_str(),
			               ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f,
			               ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f,
			               s.x0, s.y0, s.x1, s.y1, s.x2, s.y2, s.x3, s.y3, w, h );
			FFGLLog::LogToHost( line );
		}
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "Wiper: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

void WiperPlugin::RebuildStepSets()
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

void WiperPlugin::RebuildDirectionMap()
{
	directionBySlice.clear();
	for( const SliceDirection& d : cachedDirections )
		directionBySlice.emplace( d.slice, d.wiper );
}

void WiperPlugin::ReloadSequenceFileIfChanged()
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
		// Same file, second pass, own parser (DirectionsParser.h explains why
		// it isn't part of the shared SequenceFileParser copy). A file without
		// the key -- every file the editor writes today -- gives an empty list,
		// i.e. every slice on Auto.
		const bool directionsParsed = ParseDirectionsFile( resolvedPath, cachedDirections );
		if( !directionsParsed )
			cachedDirections.clear();
		RebuildDirectionMap();
		lastSequenceMTime = currentMTime;
		RebuildStepSets();
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 sequence(s)" / "0 direction(s)"). Vedenje ostane
		// isto kot pri prazni datoteki: All Slices, vse smeri na Auto. Napako
		// smeri javi le ločena vrstica spodaj, zato tu števila smeri tedaj ni.
		if( parsed )
			FFGLLog::LogToHost( ( "Wiper: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s), " +
			                      std::to_string( cachedEnvelopes.size() ) + " envelope(s)" +
			                      ( directionsParsed ? ", " + std::to_string( cachedDirections.size() ) + " direction(s)"
			                                         : std::string() ) +
			                      " from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "Wiper: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences, envelopes or hidden list, playing All Slices" +
			                      ( directionsParsed ? "; " + std::to_string( cachedDirections.size() ) + " direction(s) kept"
			                                         : std::string() ) )
			                        .c_str() );
		if( !directionsParsed )
			FFGLLog::LogToHost( ( "Wiper: directions PARSE FAILED: " + resolvedPath +
			                      " -- every slice on Auto" )
			                        .c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		cachedSequences.clear();
		hiddenSliceNames.clear();
		cachedEnvelopes.clear();
		cachedDirections.clear();
		RebuildDirectionMap();
		RebuildStepSets();
		FFGLLog::LogToHost( ( "Wiper: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
		UpdateEnvelopeDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

// Identical rules to Chaser's: two dropdowns over one list split by the
// "generated" flag, both pinned by name, and a placeholder-only list never
// overwrites the remembered selection.
void WiperPlugin::UpdateSequenceDropdownIfChanged()
{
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

// "Linear" + the file's curves, pinned by name, same placeholder rule. For
// Wiper the curve is the EDGE POSITION over the wipe's time, not an opacity.
void WiperPlugin::UpdateEnvelopeDropdownIfChanged()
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
}

const ChaserEnvelope* WiperPlugin::SelectedEnvelope() const
{
	if( envelopeIndex > 0 && static_cast< size_t >( envelopeIndex - 1 ) < cachedEnvelopes.size() )
		return &cachedEnvelopes[ static_cast< size_t >( envelopeIndex - 1 ) ];
	return nullptr;
}

// SetParamVisibility only flags a pending host event (no GL, no host call),
// so it is safe from a setter, including instantiateGL's default push -- same
// as Chaser's Sustain/Release.
void WiperPlugin::UpdateModeParamVisibility()
{
	const bool manual = mode == kModeManual;
	SetParamVisibility( PT_STEP, !manual, true );
	SetParamVisibility( PT_OVERLAP, !manual, true );
	SetParamVisibility( PT_LOOPS, !manual, true );
	SetParamVisibility( PT_NEXT, manual, true );
	SetParamVisibility( PT_SPEED, manual, true );
}

FFResult WiperPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "wiper.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "wiper.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Wiper: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Wiper: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Wiper: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	glGenTextures( 1, &sliceDataTexture );
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA32F, static_cast< GLsizei >( kMaxSlices ), kDataRows, 0, GL_RGBA, GL_FLOAT, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	FFGLLog::LogToHost( "Wiper: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult WiperPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Wiper: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
		               pGL ? static_cast< int >( pGL->numInputTextures ) : -1,
		               currentViewport.width, currentViewport.height );
		FFGLLog::LogToHost( buf );
	}

	// Before the input-texture check on purpose (Chaser/CLAUDE.md).
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& inputTexture = *pGL->inputTextures[ 0 ];

	// Visible slices (hidden ones dropped from the hit test too), smallest
	// quad first so a nested slice wins inside itself.
	const std::unordered_set< std::string_view > hidden( hiddenSliceNames.begin(), hiddenSliceNames.end() );
	std::vector< std::pair< float, const SliceInfo* > > byArea;
	byArea.reserve( allSlicesFromFile.size() );
	for( const SliceInfo& s : allSlicesFromFile )
	{
		if( hidden.count( s.sliceName ) == 0 )
			byArea.emplace_back( QuadArea( s ), &s );
	}
	if( byArea.size() > kMaxSlices )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "Wiper: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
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
	const int totalSlots = static_cast< int >( byArea.size() );

	// Rezine so naložene, a so vse skrite ("Hide all"): to mora izgledati,
	// kot da je skrita vsaka rezina posebej (vsak piksel gre po poti "izven
	// vseh rezin", Show Original odloči), nikoli kot passthrough "nič
	// naloženo", ki bi ga dal SliceCount 0. Spodaj se zato naloži en stolpec,
	// ki ga noben piksel ne zadene (trik iz Random/Chaser). Prehod v log enkrat.
	const bool allSlicesHidden = totalSlots == 0 && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Wiper: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; nothing is wiped" )
		                              .c_str()
		                        : ( allSlicesFromFile.empty() ? std::string( "Wiper: no slices loaded any more (were all hidden)" )
		                                                      : std::string( "Wiper: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}

	// ---- The selected sequence (Pattern wins over Sequence unless Off) ----
	const ChaserSequence* chosen     = nullptr;
	size_t                chosenSlot = 0;
	if( patternIndex > 0 && static_cast< size_t >( patternIndex - 1 ) < patternSequenceIndices.size() )
	{
		chosenSlot = patternSequenceIndices[ static_cast< size_t >( patternIndex - 1 ) ];
		chosen     = &cachedSequences[ chosenSlot ];
	}
	else if( !userSequenceIndices.empty() )
	{
		const int clampedIndex = std::min( std::max( sequenceIndex, 0 ), static_cast< int >( userSequenceIndices.size() ) - 1 );
		chosenSlot             = userSequenceIndices[ static_cast< size_t >( clampedIndex ) ];
		chosen                 = &cachedSequences[ chosenSlot ];
	}
	const std::vector< StepNameSet >* chosenSets =
	    ( chosen && chosenSlot < cachedStepSets.size() ) ? &cachedStepSets[ chosenSlot ] : nullptr;
	const int stepCount = chosenSets ? std::max( 1, static_cast< int >( chosenSets->size() ) ) : 1;

	const ChaserEnvelope* envelope = SelectedEnvelope();
	const float           tail     = wipe::TailFromLength( length );
	const bool            manual   = mode == kModeManual;
	const double          now      = NowSeconds();
	const double          duration = std::min( std::max( speedSeconds, kSpeedMin ), kSpeedMax );
	if( manual )
		manualWipes.Prune( now, duration );

	const wipe::AutoPosition autoPos      = wipe::AutoStepPosition( step, wipe::LoopsFromParam( loops ), stepCount );
	const float              autoDuration = wipe::WipeDurationSteps( overlap );

	// The Sequence Editor's monitor, at most once a second. stepIndex is the
	// Step-driven position in Auto and the last Next-fired step in Manual.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "sequence", StatusWriter::Pick( lastDropdownNames, sequenceIndex ) );
		status.Add( "pattern", StatusWriter::Pick( lastPatternDropdownNames, patternIndex ) );
		status.Add( "envelope", StatusWriter::Pick( lastEnvelopeDropdownNames, envelopeIndex ) );
		status.Add( "mode", manual ? "Manual" : "Auto" );
		status.Add( "step", static_cast< double >( step ) );
		status.Add( "stepIndex", !chosenSets ? 0 : manual ? std::max( 0, manualWipes.LastStep() ) : autoPos.stepFloor );
		status.Add( "stepCount", chosenSets ? stepCount : 0 );
		status.Add( "slices", totalSlots );
		// Samo ko velja: monitor tako loči "0 rezin, ker so vse skrite" od
		// "0 rezin, nič naloženo".
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Commit();
	}

	// ---- Per slice: direction + the wipes running over it ----
	std::vector< float > rowVerts01( static_cast< size_t >( std::max( totalSlots, 1 ) ) * 4, 0.0f );
	std::vector< float > rowVerts23( rowVerts01.size(), 0.0f );
	std::vector< float > rowEdges( rowVerts01.size(), -1.0f );
	std::vector< float > rowReverse( rowVerts01.size(), 0.0f );
	std::vector< float > rowDir( rowVerts01.size(), 0.0f );
	int                  litSlices = 0;

	for( int i = 0; i < totalSlots; ++i )
	{
		const SliceInfo&  s         = *byArea[ static_cast< size_t >( i ) ].second;
		const std::string& sliceName = s.sliceName;
		const size_t      o         = static_cast< size_t >( i ) * 4;

		rowVerts01[ o + 0 ] = s.x0;
		rowVerts01[ o + 1 ] = s.y0;
		rowVerts01[ o + 2 ] = s.x1;
		rowVerts01[ o + 3 ] = s.y1;
		rowVerts23[ o + 0 ] = s.x2;
		rowVerts23[ o + 1 ] = s.y2;
		rowVerts23[ o + 2 ] = s.x3;
		rowVerts23[ o + 3 ] = s.y3;

		const float xs[ 4 ] = { s.x0, s.x1, s.x2, s.x3 };
		const float ys[ 4 ] = { s.y0, s.y1, s.y2, s.y3 };
		float       w = 0.0f, h = 0.0f;
		wipe::SliceExtent( xs, ys, w, h );
		auto                  found  = directionBySlice.find( sliceName );
		const WiperDirection  wanted = found != directionBySlice.end() ? found->second : WiperDirection::Auto;
		const wipe::Direction dir    = wipe::ApplyToggles( wipe::ResolveBaseDirection( wanted, w, h ), swapDirections, flipDirection );
		rowDir[ o + 0 ]              = static_cast< float >( dir.axis );
		rowDir[ o + 1 ]              = dir.mirror ? 1.0f : 0.0f;

		// No sequence: every slice is in the one and only step.
		auto inStep = [ & ]( int stepIndex ) {
			if( !chosenSets )
				return true;
			if( stepIndex < 0 || stepIndex >= static_cast< int >( chosenSets->size() ) )
				return false;
			return ( *chosenSets )[ static_cast< size_t >( stepIndex ) ].count( sliceName ) != 0;
		};

		wipe::WipeHit hits[ wipe::kMaxWipesPerSlice ];
		const int     n = manual ? wipe::ManualWipeHits( manualWipes, now, duration, stepCount, inStep, hits )
		                         : wipe::AutoWipeHits( autoPos, autoDuration, inStep, hits );
		for( int k = 0; k < n; ++k )
		{
			rowEdges[ o + static_cast< size_t >( k ) ] = wipe::EdgePosition( hits[ k ].t, tail, envelope );
			const bool rev                             = dir.reverse != wipe::StepFlips( hits[ k ].step, oddEven );
			rowReverse[ o + static_cast< size_t >( k ) ] = rev ? 1.0f : 0.0f;
		}
		if( n > 0 )
			++litSlices;
	}

	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	if( totalSlots > 0 )
	{
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts01.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts23.data() );
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, rowVerts01.data(), rowVerts23.data(), nullptr, totalSlots,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowEdges.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 3, totalSlots, 1, GL_RGBA, GL_FLOAT, rowReverse.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 4, totalSlots, 1, GL_RGBA, GL_FLOAT, rowDir.data() );
		glActiveTexture( GL_TEXTURE0 );
	}
	else if( allSlicesHidden )
	{
		// Vse rezine skrite: en 1 px stolpec daleč izven platna, brez valov.
		// Noben piksel ga ne zadene, zato vsi gredo po običajni poti "izven
		// vseh rezin" (Show Original odloči), ne passthrough. Shader ostane
		// nespremenjen.
		const float offCanvas01[ 4 ] = { -10.0f, -10.0f, -9.0f, -10.0f };
		const float offCanvas23[ 4 ] = { -9.0f, -9.0f, -10.0f, -9.0f };
		const float noWipes[ 4 ]     = { -1.0f, -1.0f, -1.0f, -1.0f };
		const float zeros[ 4 ]       = { 0.0f, 0.0f, 0.0f, 0.0f };
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, offCanvas01 );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, 1, 1, GL_RGBA, GL_FLOAT, offCanvas23 );
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, offCanvas01, offCanvas23, nullptr, 1,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, 1, 1, GL_RGBA, GL_FLOAT, noWipes );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 3, 1, 1, GL_RGBA, GL_FLOAT, zeros );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 4, 1, 1, GL_RGBA, GL_FLOAT, zeros );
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
	// 0 naloženih rezin ostane SliceCount 0 = shaderjev passthrough; vse
	// skrite pa 1 (stolpec zgoraj), torej kot vsaka skrita rezina.
	shader.Set( "SliceCount", allSlicesHidden ? 1 : totalSlots );
	shader.Set( "Tail", tail );
	shader.Set( "ShowOriginal", showOriginal ? 1.0f : 0.0f );

	if( !loggedRenderDiagnostics )
	{
		loggedRenderDiagnostics = true;
		char buf[ 512 ];
		std::snprintf( buf, sizeof( buf ),
		               "Wiper: first render -- viewport %ux%u, tex %ux%u, maxUV %.3f,%.3f | slices %d (%d wiping), uniformLoc SliceData=%d | sequence '%s' steps %d mode %s step=%.3f loops %d overlap %.2f envelope '%s' | %zu direction(s)",
		               currentViewport.width, currentViewport.height,
		               inputTexture.Width, inputTexture.Height, maxUV.s, maxUV.t,
		               totalSlots, litSlices, shader.FindUniform( "SliceData" ),
		               chosen ? chosen->name.c_str() : kNoSequenceLabel, stepCount,
		               manual ? "Manual" : "Auto", step, wipe::LoopsFromParam( loops ), overlap,
		               envelope ? envelope->name.c_str() : kLinearEnvelopeLabel,
		               cachedDirections.size() );
		FFGLLog::LogToHost( buf );
	}

	sliceGrid.Bind( shader.GetGLID() );
	quad.Draw();
	sliceGrid.Unbind();

	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult WiperPlugin::DeInitGL()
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

FFResult WiperPlugin::SetFloatParameter( unsigned int dwIndex, float value )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	switch( dwIndex )
	{
	case PT_PROJECT:
		// Skrit parameter (glej konstruktor): vrednost iz starejse kompozicije,
		// ki je kazala na drug projekt, se namenoma prezre.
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
	case PT_MODE:
		mode = RoundToInt( value ) == kModeManual ? kModeManual : kModeAuto;
		UpdateModeParamVisibility();
		break;
	case PT_NEXT:
		// Only in Manual: in Auto the button is hidden, and a stray trigger
		// (a MIDI map left over) must not queue wipes that would all fire the
		// moment Mode is switched.
		if( value != 0.0f && mode == kModeManual )
		{
			int stepCount = 1;
			if( patternIndex > 0 && static_cast< size_t >( patternIndex - 1 ) < patternSequenceIndices.size() )
				stepCount = static_cast< int >( cachedSequences[ patternSequenceIndices[ static_cast< size_t >( patternIndex - 1 ) ] ].steps.size() );
			else if( !userSequenceIndices.empty() )
			{
				const int clampedIndex = std::min( std::max( sequenceIndex, 0 ), static_cast< int >( userSequenceIndices.size() ) - 1 );
				stepCount              = static_cast< int >( cachedSequences[ userSequenceIndices[ static_cast< size_t >( clampedIndex ) ] ].steps.size() );
			}
			manualWipes.Hit( NowSeconds(), std::max( 1, stepCount ) );
		}
		break;
	case PT_SPEED:
		speedSeconds = std::min( std::max( value, kSpeedMin ), kSpeedMax );
		break;
	case PT_LENGTH:
		length = value;
		break;
	case PT_OVERLAP:
		overlap = value;
		break;
	case PT_LOOPS:
		loops = std::min( std::max( value, kLoopsMin ), kLoopsMax );
		break;
	case PT_ENVELOPE:
		envelopeIndex = RoundToInt( value );
		if( lastEnvelopeDropdownNames.size() > 1 && envelopeIndex >= 0 && envelopeIndex < static_cast< int >( lastEnvelopeDropdownNames.size() ) )
			lastSelectedEnvelopeName = envelopeIndex > 0 ? lastEnvelopeDropdownNames[ static_cast< size_t >( envelopeIndex ) ] : std::string();
		break;
	case PT_FLIP:
		flipDirection = value > 0.5f;
		break;
	case PT_ODD_EVEN:
		oddEven = value > 0.5f;
		break;
	case PT_SWAP:
		swapDirections = value > 0.5f;
		break;
	case PT_SHOW_ORIGINAL:
		showOriginal = value > 0.5f;
		break;
	default:
	{
		// NEVER FF_FAIL: the SDK deletes the instance on any failing setter
		// during instantiateGL's default push (Chaser/CLAUDE.md).
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Wiper: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult WiperPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Wiper: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float WiperPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_PATTERN:
		return static_cast< float >( patternIndex );
	case PT_SEQUENCE:
		return static_cast< float >( sequenceIndex );
	case PT_STEP:
		return step;
	case PT_MODE:
		return static_cast< float >( mode );
	case PT_NEXT:
		return 0.0f;// momentary
	case PT_SPEED:
		return speedSeconds;
	case PT_LENGTH:
		return length;
	case PT_OVERLAP:
		return overlap;
	case PT_LOOPS:
		return loops;
	case PT_ENVELOPE:
		return static_cast< float >( envelopeIndex );
	case PT_FLIP:
		return flipDirection ? 1.0f : 0.0f;
	case PT_ODD_EVEN:
		return oddEven ? 1.0f : 0.0f;
	case PT_SWAP:
		return swapDirections ? 1.0f : 0.0f;
	case PT_SHOW_ORIGINAL:
		return showOriginal ? 1.0f : 0.0f;
	}
	return 0.0f;
}
