#include "DelayerPlugin.h"
#include <ffglex/FFGLScopedFBOBinding.h>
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
// anywhere, same convention as every sibling. Panel order IS parameter order
// in FFGL, so these indices are what a saved composition stores: never
// reorder or insert in the middle once a composition with Delayer exists --
// append instead.
//
// No Scaling: the reference has Fill/Mask, nothing in this repo implements
// anything but Mask (Chaser carries a hidden placeholder for exactly that
// reason), so Delayer, being new, simply doesn't have the slot.
constexpr unsigned int PT_PROJECT       = 0;
constexpr unsigned int PT_PATTERN       = 1;
constexpr unsigned int PT_SEQUENCE      = 2;
constexpr unsigned int PT_DELAY         = 3;
constexpr unsigned int PT_UNIT          = 4;
constexpr unsigned int PT_QUALITY       = 5;
constexpr unsigned int PT_REVERSE       = 6;
constexpr unsigned int PT_AUTO_RESET    = 7;
constexpr unsigned int PT_SHOW_ORIGINAL = 8;

// Delay is the delay of the LAST step, in the chosen unit. One range serves
// all three units (FFGL has no range-change event, so it cannot follow Unit);
// 0..16 keeps the useful values of each -- a few frames of ripple, 0.5-4 s,
// 1-8 beats -- on a draggable stretch of the slider (../ColorGrade/CLAUDE.md
// -> "Why the ranges are narrow"). Above what the VRAM budget holds, the
// depth is capped and logged, never refused.
constexpr float kDelayMin     = 0.0f;
constexpr float kDelayMax     = 16.0f;
constexpr float kQualityMin   = 0.0f;
constexpr float kQualityMax   = 100.0f;
constexpr float kAutoResetMin = 1.0f;// minutes
constexpr float kAutoResetMax = 60.0f;

// A Quality / viewport change replaces the whole history (one copy of every
// frame held), so it waits until the value has stood still this long:
// dragging the slider must not reallocate gigabytes on every frame.
constexpr double kResizeSettleSeconds = 0.25;

// One column per slice in the SliceData texture; same cap as Chaser.
constexpr size_t kMaxSlices = 1024;
constexpr int    kDataRows  = 3;

// Texture units: 0 input, 1 SliceData, 2.. the history chunks (Ring0..Ring9).
constexpr int kRingUnitBase = 2;

// SliceData row 2, .x: what a slice shows.
constexpr float kShowNothing = 0.0f;// in no step: like outside every slice (Show Original)
constexpr float kShowLive    = 1.0f;// age 0: the input itself, full resolution
constexpr float kShowHistory = 2.0f;// a past frame from the history

int RoundToInt( float value )
{
	return static_cast< int >( std::floor( value + 0.5f ) );
}

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (DELAYER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Delayer.bundle/Contents/MacOS/Delayer -> .../Delayer.bundle/Contents/Resources).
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
	return DELAYER_SHADER_DIR;
#endif
}

std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "Delayer: shader file NOT readable: " + path.str() ).c_str() );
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

// No sequence = one step holding the whole wall, the meaning "All Slices" has
// in every sibling. For Delayer that is "no delay anywhere": the first step
// is never delayed.
const char kNoSequenceLabel[] = "All Slices";

const char* UnitLabel( delay::Unit unit )
{
	switch( unit )
	{
	case delay::Unit::Frames:
		return "frames";
	case delay::Unit::Beats:
		return "beats";
	default:
		return "s";
	}
}

double MegaBytes( std::uint64_t bytes )
{
	return static_cast< double >( bytes ) / ( 1024.0 * 1024.0 );
}
}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< DelayerPlugin >,
	"P6DL",             // Plugin unique ID (4 chars) -- never change it, saved compositions reference it
	"Planet 6 Delayer", // Plugin name (16 chars max, FFGL PluginInfoStruct) -- exactly 16
	2,                  // API major version
	1,                  // API minor version
	1,                  // Plugin major version
	0,                  // Plugin minor version
	FF_EFFECT,          // Plugin type
	"Delays each slice by its step in the sequence: the first step live, the last step by Delay",
	"github.com/gregorkunc/resolume_plugin" );

// A parameter with SetParamRange speaks REAL units with the host in both
// directions (root CLAUDE.md). Same pattern as ColorGrade and Wiper.
void DelayerPlugin::AddRangedParam( unsigned int index, const char* name, float defaultValue, float lo, float hi )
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

DelayerPlugin::DelayerPlugin()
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

	AddRangedParam( PT_DELAY, "Delay", delayValue, kDelayMin, kDelayMax );

	SetParamInfo( PT_UNIT, "Unit", FF_TYPE_OPTION, static_cast< float >( unitIndex ) );
	SetParamElements( PT_UNIT, { "Frames", "Seconds", "Beats" }, { 0.0f, 1.0f, 2.0f }, false );

	AddRangedParam( PT_QUALITY, "Quality", quality, kQualityMin, kQualityMax );
	SetParamInfo( PT_REVERSE, "Reverse", FF_TYPE_BOOLEAN, reverse );
	AddRangedParam( PT_AUTO_RESET, "Auto Reset", autoResetMinutes, kAutoResetMin, kAutoResetMax );
	SetParamInfo( PT_SHOW_ORIGINAL, "Show Original", FF_TYPE_BOOLEAN, showOriginal );

	UpdateDelayDisplayName();

	// Both files load NOW, not on the first rendered frame (Chaser/CLAUDE.md:
	// "Both files must load in the CONSTRUCTOR"). After the SetParamInfo calls
	// above, which the dropdown rebuilds depend on.
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	static int nextInstanceId = 1;
	instanceId                = nextInstanceId++;
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: created instance #%d", instanceId );
	FFGLLog::LogToHost( buf );

	status.Begin( "Delayer", instanceId );
}

DelayerPlugin::~DelayerPlugin()
{
	char buf[ 96 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: destroyed instance #%d", instanceId );
	FFGLLog::LogToHost( buf );
}

double DelayerPlugin::NowSeconds() const
{
	return std::chrono::duration< double >( std::chrono::steady_clock::now() - clockOrigin ).count();
}

// The slider's label follows Unit ("Delay (s)", "Delay (frames)", ...): one
// range serves three units, so the number alone doesn't say what it means.
// SetParamDisplayName only flags a pending host event, like
// SetParamVisibility, so it is safe from a setter.
void DelayerPlugin::UpdateDelayDisplayName()
{
	SetParamDisplayName( PT_DELAY, std::string( "Delay (" ) + UnitLabel( delay::UnitFromIndex( unitIndex ) ) + ")", true );
}

std::string DelayerPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

std::string DelayerPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void DelayerPlugin::ReloadScreensetupIfChanged()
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
		// Obnašanje ostane isto (0 rezin -> klip gre skozi), le v logu se loči.
		if( !parsed )
		{
			FFGLLog::LogToHost( ( "Delayer: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Delayer: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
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

		std::string msg = "Delayer: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath;
		if( compWidth > 0.0f && compHeight > 0.0f )
			msg += " (XML composition " + std::to_string( static_cast< int >( compWidth ) ) + "x" + std::to_string( static_cast< int >( compHeight ) ) + ")";
		FFGLLog::LogToHost( msg.c_str() );

		// Every slice's real quad: "the delay lands on the wrong slice" is
		// otherwise indistinguishable from a Y mirror from outside (root
		// CLAUDE.md -> debugging rule).
		for( size_t i = 0; i < allSlicesFromFile.size(); ++i )
		{
			const SliceInfo& s = allSlicesFromFile[ i ];
			char             line[ 320 ];
			std::snprintf( line, sizeof( line ),
			               "Delayer:   slice[%zu] '%s' centre(%.0f,%.0f) quad(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)(%.0f,%.0f)",
			               i, s.sliceName.c_str(),
			               ( s.x0 + s.x1 + s.x2 + s.x3 ) * 0.25f,
			               ( s.y0 + s.y1 + s.y2 + s.y3 ) * 0.25f,
			               s.x0, s.y0, s.x1, s.y1, s.x2, s.y2, s.x3, s.y3 );
			FFGLLog::LogToHost( line );
		}
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "Delayer: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

void DelayerPlugin::RebuildStepSets()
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

void DelayerPlugin::ReloadSequenceFileIfChanged()
{
	const std::string resolvedPath = ResolveSequenceFilePath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	const bool needsReparse = ( resolvedPath != lastResolvedSequencePath ) ||
	                          ( fileReadable && ( !lastSequenceReadable || currentMTime != lastSequenceMTime ) );

	if( fileReadable && needsReparse )
	{
		const bool parsed = ParseSequenceFile( resolvedPath, cachedSequences, hiddenSliceNames );
		if( !parsed )
		{
			cachedSequences.clear();
			hiddenSliceNames.clear();
		}
		lastSequenceMTime = currentMTime;
		RebuildStepSets();
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 sequence(s)"). Obnašanje ostane isto: brez
		// sekvence ena sama stopnja, nič zakasnjeno.
		if( parsed )
			FFGLLog::LogToHost( ( "Delayer: loaded " + std::to_string( cachedSequences.size() ) + " sequence(s) from " + resolvedPath ).c_str() );
		else
			FFGLLog::LogToHost( ( "Delayer: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no sequences or hidden list, playing All Slices" )
			                        .c_str() );
		UpdateSequenceDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		cachedSequences.clear();
		hiddenSliceNames.clear();
		RebuildStepSets();
		FFGLLog::LogToHost( ( "Delayer: sequence file NOT readable: " + resolvedPath ).c_str() );
		UpdateSequenceDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

// Identical rules to Chaser's: two dropdowns over one list split by the
// "generated" flag, both pinned by name, and a placeholder-only list never
// overwrites the remembered selection.
void DelayerPlugin::UpdateSequenceDropdownIfChanged()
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

FFResult DelayerPlugin::InitGL( const FFGLViewportStruct* vp )
{
	const std::string vertexSource   = kGLSLVersion + LoadShaderFile( "delayer.vert" );
	const std::string fragmentSource = kGLSLVersion + LoadShaderFile( "delayer.frag" );
	const std::string captureSource  = kGLSLVersion + LoadShaderFile( "delayer_capture.frag" );

	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Delayer: InitGL -- vert %zu bytes, frag %zu bytes, capture %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(), captureSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) ||
	    !captureShader.Compile( vertexSource.c_str(), captureSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Delayer: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Delayer: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	GLint layers = 0;
	glGetIntegerv( GL_MAX_ARRAY_TEXTURE_LAYERS, &layers );
	maxArrayLayers = layers > 0 ? static_cast< int >( layers ) : 256;// GL 4.1 guarantees >= 256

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

	// Every Ring unit the shader declares gets SOME array texture, so an
	// unused sampler never reads an unbound/incomplete unit.
	const unsigned char black[ 4 ] = { 0, 0, 0, 0 };
	glGenTextures( 1, &dummyArray );
	glBindTexture( GL_TEXTURE_2D_ARRAY, dummyArray );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	glTexImage3D( GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 1, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, black );
	glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );

	glGenFramebuffers( 1, &captureFbo );
	glGenFramebuffers( 1, &copyReadFbo );

	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: InitGL OK -- GL_MAX_ARRAY_TEXTURE_LAYERS %d", maxArrayLayers );
	FFGLLog::LogToHost( buf );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

GLuint DelayerPlugin::CreateChunk( int layers, int width, int height )
{
	while( glGetError() != GL_NO_ERROR )
	{
	}
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D_ARRAY, texture );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage3D( GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, width, height, layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );
	const GLenum err = glGetError();
	if( err != GL_NO_ERROR )
	{
		glDeleteTextures( 1, &texture );
		char buf[ 200 ];
		std::snprintf( buf, sizeof( buf ), "Delayer: could not allocate %d history layers at %dx%d (%.0f MB), GL error 0x%x -- the delay stays as deep as it is",
		               layers, width, height, MegaBytes( delay::FrameBytes( width, height ) * static_cast< std::uint64_t >( layers ) ), err );
		FFGLLog::LogToHost( buf );
		return 0;
	}
	return texture;
}

void DelayerPlugin::FreeStorage()
{
	if( !chunkTextures.empty() )
		glDeleteTextures( static_cast< GLsizei >( chunkTextures.size() ), chunkTextures.data() );
	chunkTextures.clear();
	chunkSizes.clear();
	history.Reset();
	storageWidth       = 0;
	storageHeight      = 0;
	resizePendingSince = -1.0;
	allocationFailed   = false;
	lastClampLogged    = -1;
}

void DelayerPlugin::LogBudgetClampIfChanged( int neededFrames, int budgetFrames, float framesPerSecond )
{
	if( neededFrames <= budgetFrames )
	{
		lastClampLogged = -1;
		return;
	}
	if( lastClampLogged == budgetFrames )
		return;
	lastClampLogged = budgetFrames;
	const std::uint64_t perFrame = delay::FrameBytes( storageWidth, storageHeight );
	char                buf[ 400 ];
	std::snprintf( buf, sizeof( buf ),
	               "Delayer: Delay needs %d frames of history at %dx%d (%.1f MB each = %.2f GB), over the %.0f GB per-instance budget -- "
	               "capped at %d frames (~%.2f s at %.0f fps). Lower Quality or Delay for the full delay.",
	               neededFrames, storageWidth, storageHeight, MegaBytes( perFrame ),
	               static_cast< double >( perFrame ) * neededFrames / ( 1024.0 * 1024.0 * 1024.0 ),
	               static_cast< double >( delay::kVramBudgetBytes ) / ( 1024.0 * 1024.0 * 1024.0 ),
	               budgetFrames, budgetFrames / static_cast< double >( framesPerSecond ), framesPerSecond );
	FFGLLog::LogToHost( buf );
}

// A new resolution: build a fresh set of chunks deep enough for what is held
// and what is needed, copy every kept frame across (scaled, one blit each) and
// free the old set. The one place Delayer stalls on purpose -- debounced in
// UpdateStorage so it happens once per settled change, not per slider tick.
void DelayerPlugin::ReplaceStorage( int width, int height, int neededFrames )
{
	const int budget = delay::BudgetFrames( width, height, delay::kVramBudgetBytes, delay::kMaxChunks * maxArrayLayers );
	const int depth  = std::max( neededFrames, history.Size() );

	std::vector< GLuint > newTextures;
	std::vector< int >    newSizes;
	int                   allocated = 0;
	for( ;; )
	{
		const int layers = delay::NextChunkLayers( static_cast< int >( newSizes.size() ), allocated, depth, budget, maxArrayLayers );
		if( layers <= 0 )
			break;
		const GLuint texture = CreateChunk( layers, width, height );
		if( texture == 0 )
			break;
		newTextures.push_back( texture );
		newSizes.push_back( layers );
		allocated += layers;
	}

	const std::vector< int > oldSizes    = chunkSizes;
	const std::vector< GLuint > oldTextures = chunkTextures;
	const int                oldWidth    = storageWidth;
	const int                oldHeight   = storageHeight;
	const std::vector< std::pair< int, int > > copies = history.Migrate( allocated );

	if( !copies.empty() )
	{
		ScopedFBOBinding fboScope( 0, ScopedFBOBinding::RB_REVERT );
		for( const auto& copy : copies )
		{
			int oc = 0, ol = 0, nc = 0, nl = 0;
			if( !delay::LocateSlot( copy.first, oldSizes, oc, ol ) || !delay::LocateSlot( copy.second, newSizes, nc, nl ) )
				continue;
			glBindFramebuffer( GL_READ_FRAMEBUFFER, copyReadFbo );
			glFramebufferTextureLayer( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, oldTextures[ static_cast< size_t >( oc ) ], 0, ol );
			glBindFramebuffer( GL_DRAW_FRAMEBUFFER, captureFbo );
			glFramebufferTextureLayer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, newTextures[ static_cast< size_t >( nc ) ], 0, nl );
			glBlitFramebuffer( 0, 0, oldWidth, oldHeight, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_LINEAR );
		}
		glBindFramebuffer( GL_READ_FRAMEBUFFER, copyReadFbo );
		glFramebufferTextureLayer( GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, captureFbo );
		glFramebufferTextureLayer( GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
	}

	if( !oldTextures.empty() )
		glDeleteTextures( static_cast< GLsizei >( oldTextures.size() ), oldTextures.data() );
	chunkTextures    = newTextures;
	chunkSizes       = newSizes;
	storageWidth     = width;
	storageHeight    = height;
	allocationFailed = false;
	lastClampLogged  = -1;

	char buf[ 240 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: history resized %dx%d -> %dx%d, %d frame(s) kept, %d chunk(s), capacity %d (%.0f MB)",
	               oldWidth, oldHeight, width, height, static_cast< int >( copies.size() ), static_cast< int >( newSizes.size() ),
	               allocated, MegaBytes( delay::FrameBytes( width, height ) * static_cast< std::uint64_t >( allocated ) ) );
	FFGLLog::LogToHost( buf );
}

void DelayerPlugin::UpdateStorage( double now, int neededFrames )
{
	if( currentViewport.width == 0 || currentViewport.height == 0 )
		return;
	int width = 0, height = 0;
	delay::HistorySize( static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ), quality, width, height );

	if( !chunkTextures.empty() && ( width != storageWidth || height != storageHeight ) )
	{
		// Keep playing from the old storage (it is sampled in normalised uv,
		// so a different resolution still lines up) until the value settles.
		if( resizePendingSince < 0.0 || width != pendingWidth || height != pendingHeight )
		{
			resizePendingSince = now;
			pendingWidth       = width;
			pendingHeight      = height;
		}
		if( now - resizePendingSince >= kResizeSettleSeconds )
		{
			ReplaceStorage( width, height, neededFrames );
			resizePendingSince = -1.0;
		}
		return;
	}
	resizePendingSince = -1.0;
	if( chunkTextures.empty() )
	{
		storageWidth  = width;
		storageHeight = height;
	}

	const int budget = delay::BudgetFrames( width, height, delay::kVramBudgetBytes, delay::kMaxChunks * maxArrayLayers );
	LogBudgetClampIfChanged( neededFrames, budget, fps.Fps() );
	if( allocationFailed )
		return;

	// At most ONE new chunk a frame: raising Delay costs a chunk allocation,
	// never a copy, and a big jump spreads over a few frames.
	const int layers = delay::NextChunkLayers( static_cast< int >( chunkSizes.size() ), history.Capacity(), neededFrames, budget, maxArrayLayers );
	if( layers <= 0 )
		return;
	const GLuint texture = CreateChunk( layers, width, height );
	if( texture == 0 )
	{
		allocationFailed = true;
		return;
	}
	const int first = history.Capacity();
	chunkTextures.push_back( texture );
	chunkSizes.push_back( layers );
	history.AddSlots( first, layers );

	char buf[ 220 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: history chunk %d added -- %d layer(s) at %dx%d, capacity %d frames (%.0f MB), %d needed",
	               static_cast< int >( chunkSizes.size() ), layers, width, height, history.Capacity(),
	               MegaBytes( delay::FrameBytes( width, height ) * static_cast< std::uint64_t >( history.Capacity() ) ), neededFrames );
	FFGLLog::LogToHost( buf );
}

// Draw the input into one history layer. Its own FBO and viewport; the host's
// FBO, viewport and blend state are restored on the way out.
void DelayerPlugin::CaptureInput( const FFGLTextureStruct& input, int slot )
{
	int chunk = 0, layer = 0;
	if( !delay::LocateSlot( slot, chunkSizes, chunk, layer ) )
		return;

	GLint savedViewport[ 4 ] = { 0, 0, 0, 0 };
	glGetIntegerv( GL_VIEWPORT, savedViewport );
	const GLboolean blendWasOn = glIsEnabled( GL_BLEND );
	if( blendWasOn )
		glDisable( GL_BLEND );

	{
		ScopedFBOBinding fboScope( captureFbo, ScopedFBOBinding::RB_REVERT );
		glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, chunkTextures[ static_cast< size_t >( chunk ) ], 0, layer );
		glViewport( 0, 0, storageWidth, storageHeight );

		ScopedShaderBinding     shaderBinding( captureShader.GetGLID() );
		ScopedSamplerActivation activateSampler( 0 );
		Scoped2DTextureBinding  textureBinding( input.Handle );
		captureShader.Set( "InputTexture", 0 );
		const FFGLTexCoords maxUV = GetMaxGLTexCoords( input );
		captureShader.Set( "MaxUV", maxUV.s, maxUV.t );
		quad.Draw();
		glFramebufferTextureLayer( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, 0, 0, 0 );
	}

	glViewport( savedViewport[ 0 ], savedViewport[ 1 ], savedViewport[ 2 ], savedViewport[ 3 ] );
	if( blendWasOn )
		glEnable( GL_BLEND );
}

FFResult DelayerPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	if( !loggedProcessEntry )
	{
		loggedProcessEntry = true;
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Delayer: ProcessOpenGL entered -- numInputTextures %d, viewport %ux%u",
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

	// ---- Time: Auto Reset, frame rate, BPM ----
	const double now = NowSeconds();
	if( delay::ShouldAutoReset( lastCallSeconds, now, autoResetMinutes ) )
	{
		char buf[ 160 ];
		std::snprintf( buf, sizeof( buf ), "Delayer: no frame for %.1f min (Auto Reset %.0f min) -- %d stale frame(s) flushed",
		               ( now - lastCallSeconds ) / 60.0, autoResetMinutes, history.Size() );
		FFGLLog::LogToHost( buf );
		history.Clear();
		fps.Reset();
	}
	lastCallSeconds = now;
	fps.Tick( now );
	const float       framesPerSecond = fps.Fps();
	const float       hostBpm         = delay::SanitizeBpm( bpm );// FF_SET_BEATINFO, via CFFGLPlugin::SetBeatInfo
	const delay::Unit unit            = delay::UnitFromIndex( unitIndex );
	const int         neededFrames    = delay::FramesNeeded( delayValue, unit, hostBpm, framesPerSecond );
	const double      maxDelaySeconds = delay::DelaySeconds( delayValue, unit, hostBpm, framesPerSecond );

	// ---- History: size it, then record this frame ----
	UpdateStorage( now, neededFrames );
	if( history.Capacity() > 0 )
	{
		const int slot = history.Push( now );
		if( slot >= 0 )
			CaptureInput( inputTexture, slot );
	}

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
	// Rezine so naložene, a so vse skrite ("Hide all"): vsak piksel mora iti
	// po poti "zunaj vseh rezin" (Show Original ali črno), kot pri vsaki
	// skriti rezini. Brez tega bi ostalo 0 rezin in shader bi šel v namerni
	// "nič naloženo" passthrough, torej bi "skrij vse" pokazal cel klip ne
	// glede na Show Original. Spodaj se zato naloži en stolpec, ki ga noben
	// piksel ne zadene (trik iz Random). Prehod v log enkrat.
	const bool allSlicesHidden = byArea.empty() && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Delayer: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; everything is drawn as outside (Show Original)" )
		                              .c_str()
		                        : ( allSlicesFromFile.empty() ? std::string( "Delayer: no slices loaded any more (were all hidden); the clip passes through" )
		                                                      : std::string( "Delayer: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}
	if( byArea.size() > kMaxSlices )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "Delayer: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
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

	// ---- Per slice: which past frame ----
	std::vector< float > rowVerts01( static_cast< size_t >( std::max( totalSlots, 1 ) ) * 4, 0.0f );
	std::vector< float > rowVerts23( rowVerts01.size(), 0.0f );
	std::vector< float > rowShow( rowVerts01.size(), 0.0f );
	int                  delayedSlices = 0;
	int                  locateFailures = 0;// rezine, ki so zaradi LocateSlot pokazale živo sliko
	int                  locateFailedSlot = -1;
	int                  locateFailedAge  = 0;
	float                maxFractionInUse = 0.0f;// največji delež zakasnitve med rezinami v kakšnem koraku

	for( int i = 0; i < totalSlots; ++i )
	{
		const SliceInfo&   s         = *byArea[ static_cast< size_t >( i ) ].second;
		const std::string& sliceName = s.sliceName;
		const size_t       o         = static_cast< size_t >( i ) * 4;

		rowVerts01[ o + 0 ] = s.x0;
		rowVerts01[ o + 1 ] = s.y0;
		rowVerts01[ o + 2 ] = s.x1;
		rowVerts01[ o + 3 ] = s.y1;
		rowVerts23[ o + 0 ] = s.x2;
		rowVerts23[ o + 1 ] = s.y2;
		rowVerts23[ o + 2 ] = s.x3;
		rowVerts23[ o + 3 ] = s.y3;

		// No sequence: every slice is in the one and only step.
		const int position = delay::PlayPosition( stepCount, reverse, [ & ]( int stepIndex ) {
			if( !chosenSets )
				return true;
			if( stepIndex < 0 || stepIndex >= static_cast< int >( chosenSets->size() ) )
				return false;
			return ( *chosenSets )[ static_cast< size_t >( stepIndex ) ].count( sliceName ) != 0;
		} );
		if( position < 0 )
		{
			rowShow[ o + 0 ] = kShowNothing;
			continue;
		}

		const float fraction = delay::StepFraction( position, stepCount );
		maxFractionInUse     = std::max( maxFractionInUse, fraction );
		int         age      = 0;
		if( history.Size() > 1 )
		{
			age = unit == delay::Unit::Frames ? delay::FrameAge( delayValue, fraction )
			                                  : history.AgeForTime( now - maxDelaySeconds * static_cast< double >( fraction ) );
			age = std::min( age, history.Size() - 1 );// older than held: the oldest frame
		}
		if( age <= 0 )
		{
			rowShow[ o + 0 ] = kShowLive;
			continue;
		}
		int chunk = 0, layer = 0;
		if( !delay::LocateSlot( history.AtAge( age ).slot, chunkSizes, chunk, layer ) )
		{
			// Ne bi se smelo zgoditi (slot zunaj kosov zgodovine). Ostane
			// živa slika, a ne več tiho: spodaj en log na prehod.
			rowShow[ o + 0 ] = kShowLive;
			if( locateFailures++ == 0 )
			{
				locateFailedSlot = history.AtAge( age ).slot;
				locateFailedAge  = age;
			}
			continue;
		}
		rowShow[ o + 0 ] = kShowHistory;
		rowShow[ o + 1 ] = static_cast< float >( chunk );
		rowShow[ o + 2 ] = static_cast< float >( layer );
		rowShow[ o + 3 ] = static_cast< float >( age );// diagnostics only
		++delayedSlices;
	}

	// The Sequence Editor's monitor, at most once a second. "delay" is the
	// current maximum delay in seconds whatever the unit (Frames convert with
	// the measured frame rate, Beats with the host BPM); "unit" is the Unit
	// dropdown's label.
	// "effectiveDelay" (s) je zakasnitev, ki jo najgloblje zakasnjena rezina
	// res kaže: manj od "delay", dokler zgodovina ni dovolj globoka (pravkar
	// dodana, Auto Reset, VRAM budget, neuspela alokacija), in 0, ko ni
	// zakasnjena nobena rezina (brez sekvence, en korak, vse skrite). Zato je
	// ta blok za zanko po rezinah, ki določi maxFractionInUse. "delay"
	// ostane zaradi združljivosti. "allHidden" samo, ko velja.
	if( status.Due() )
	{
		static const char* const kUnitNames[] = { "Frames", "Seconds", "Beats" };
		status.Add( "project", selectedProjectName );
		status.Add( "sequence", StatusWriter::Pick( lastDropdownNames, sequenceIndex ) );
		status.Add( "pattern", StatusWriter::Pick( lastPatternDropdownNames, patternIndex ) );
		status.Add( "slices", totalSlots );
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Add( "delay", maxDelaySeconds );
		status.Add( "effectiveDelay", delay::EffectiveDelaySeconds( history, now, delayValue, unit, maxDelaySeconds, maxFractionInUse ) );
		status.Add( "unit", kUnitNames[ std::min( std::max( unitIndex, 0 ), 2 ) ] );
		status.Commit();
	}

	if( ( locateFailures > 0 ) != locateSlotFailureLogged )
	{
		locateSlotFailureLogged = locateFailures > 0;
		if( locateSlotFailureLogged )
		{
			char buf[ 220 ];
			std::snprintf( buf, sizeof( buf ),
			               "Delayer: history slot %d (age %d) not in any chunk (%d chunk(s), capacity %d) -- %d slice(s) show the LIVE frame instead of the delayed one",
			               locateFailedSlot, locateFailedAge, static_cast< int >( chunkSizes.size() ), history.Capacity(), locateFailures );
			FFGLLog::LogToHost( buf );
		}
		else
		{
			FFGLLog::LogToHost( "Delayer: history slots resolve again (no slice falls back to the live frame)" );
		}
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
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowShow.data() );
	}
	else if( allSlicesHidden )
	{
		// Vse rezine skrite: en 1 px stolpec daleč izven platna s kShowNothing.
		// Noben piksel ga ne zadene, zato vsi gredo po poti "zunaj vseh rezin"
		// (live * ShowOriginal), ne v passthrough. Shader ostane nespremenjen.
		const float offCanvas01[ 4 ] = { -10.0f, -10.0f, -9.0f, -10.0f };
		const float offCanvas23[ 4 ] = { -9.0f, -9.0f, -10.0f, -9.0f };
		const float nothing[ 4 ]     = { kShowNothing, 0.0f, 0.0f, 0.0f };
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, offCanvas01 );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, 1, 1, GL_RGBA, GL_FLOAT, offCanvas23 );
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, offCanvas01, offCanvas23, nullptr, 1,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, 1, 1, GL_RGBA, GL_FLOAT, nothing );
	}
	else
	{
		// Nic nalozeno (SliceCount 0, passthrough): prazna mreza.
		sliceGrid.Update( SliceGrid::Reject::QuadOnly, nullptr, nullptr, nullptr, 0,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
	}
	for( int c = 0; c < delay::kMaxChunks; ++c )
	{
		glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + kRingUnitBase + c ) );
		glBindTexture( GL_TEXTURE_2D_ARRAY, c < static_cast< int >( chunkTextures.size() ) ? chunkTextures[ static_cast< size_t >( c ) ] : dummyArray );
	}
	glActiveTexture( GL_TEXTURE0 );

	ScopedSamplerActivation activateSampler( 0 );
	Scoped2DTextureBinding  textureBinding( inputTexture.Handle );

	shader.Set( "InputTexture", 0 );
	shader.Set( "SliceData", 1 );
	char ringName[ 8 ] = "Ring0";
	for( int c = 0; c < delay::kMaxChunks; ++c )
	{
		ringName[ 4 ] = static_cast< char >( '0' + c );
		shader.Set( ringName, kRingUnitBase + c );
	}
	const FFGLTexCoords maxUV = GetMaxGLTexCoords( inputTexture );
	shader.Set( "MaxUV", maxUV.s, maxUV.t );
	shader.Set( "CanvasSizePx", static_cast< float >( currentViewport.width ), static_cast< float >( currentViewport.height ) );
	// 0 rezin naloženih ostane SliceCount 0 = shaderjev passthrough; vse
	// skrite pa 1 (stolpec zgoraj), torej "zunaj vseh rezin".
	shader.Set( "SliceCount", allSlicesHidden ? 1 : totalSlots );
	shader.Set( "ShowOriginal", showOriginal ? 1.0f : 0.0f );

	if( !loggedRenderDiagnostics )
	{
		loggedRenderDiagnostics = true;
		char buf[ 512 ];
		std::snprintf( buf, sizeof( buf ),
		               "Delayer: first render -- viewport %ux%u, tex %ux%u, maxUV %.3f,%.3f | slices %d (%d delayed), uniformLoc SliceData=%d | "
		               "sequence '%s' steps %d reverse %d | Delay %.2f %s = %.3f s at %.0f fps / %.1f BPM, %d frame(s) needed | history %dx%d capacity %d",
		               currentViewport.width, currentViewport.height, inputTexture.Width, inputTexture.Height, maxUV.s, maxUV.t,
		               totalSlots, delayedSlices, shader.FindUniform( "SliceData" ),
		               chosen ? chosen->name.c_str() : kNoSequenceLabel, stepCount, reverse ? 1 : 0,
		               delayValue, UnitLabel( unit ), maxDelaySeconds, framesPerSecond, hostBpm, neededFrames,
		               storageWidth, storageHeight, history.Capacity() );
		FFGLLog::LogToHost( buf );
	}

	sliceGrid.Bind( shader.GetGLID() );
	quad.Draw();
	sliceGrid.Unbind();

	for( int c = delay::kMaxChunks - 1; c >= 0; --c )
	{
		glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + kRingUnitBase + c ) );
		glBindTexture( GL_TEXTURE_2D_ARRAY, 0 );
	}
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult DelayerPlugin::DeInitGL()
{
	sliceGrid.DeInitGL();
	FreeStorage();
	shader.FreeGLResources();
	captureShader.FreeGLResources();
	quad.Release();
	if( sliceDataTexture != 0 )
	{
		glDeleteTextures( 1, &sliceDataTexture );
		sliceDataTexture = 0;
	}
	if( dummyArray != 0 )
	{
		glDeleteTextures( 1, &dummyArray );
		dummyArray = 0;
	}
	if( captureFbo != 0 )
	{
		glDeleteFramebuffers( 1, &captureFbo );
		captureFbo = 0;
	}
	if( copyReadFbo != 0 )
	{
		glDeleteFramebuffers( 1, &copyReadFbo );
		copyReadFbo = 0;
	}
	fps.Reset();
	lastCallSeconds = -1.0;
	return FF_SUCCESS;
}

FFResult DelayerPlugin::SetFloatParameter( unsigned int dwIndex, float value )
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
	case PT_DELAY:
		delayValue = std::isfinite( value ) ? std::min( std::max( value, kDelayMin ), kDelayMax ) : delayValue;
		break;
	case PT_UNIT:
		unitIndex = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		UpdateDelayDisplayName();
		break;
	case PT_QUALITY:
		quality = std::isfinite( value ) ? std::min( std::max( value, kQualityMin ), kQualityMax ) : quality;
		break;
	case PT_REVERSE:
		reverse = value > 0.5f;
		break;
	case PT_AUTO_RESET:
		autoResetMinutes = std::isfinite( value ) ? std::min( std::max( value, kAutoResetMin ), kAutoResetMax ) : autoResetMinutes;
		break;
	case PT_SHOW_ORIGINAL:
		showOriginal = value > 0.5f;
		break;
	default:
	{
		// NEVER FF_FAIL: the SDK deletes the instance on any failing setter
		// during instantiateGL's default push (Chaser/CLAUDE.md).
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Delayer: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

FFResult DelayerPlugin::SetTextParameter( unsigned int index, const char* /*value*/ )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "Delayer: ignoring unknown text param index %u", index );
	FFGLLog::LogToHost( buf );
	return FF_SUCCESS;
}

float DelayerPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_PATTERN:
		return static_cast< float >( patternIndex );
	case PT_SEQUENCE:
		return static_cast< float >( sequenceIndex );
	case PT_DELAY:
		return delayValue;
	case PT_UNIT:
		return static_cast< float >( unitIndex );
	case PT_QUALITY:
		return quality;
	case PT_REVERSE:
		return reverse ? 1.0f : 0.0f;
	case PT_AUTO_RESET:
		return autoResetMinutes;
	case PT_SHOW_ORIGINAL:
		return showOriginal ? 1.0f : 0.0f;
	}
	return 0.0f;
}
