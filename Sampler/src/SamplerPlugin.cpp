#include "SamplerPlugin.h"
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
#include <utility>
#include <vector>

using namespace ffglex;

namespace
{
// Flat, group-free parameter list in panel order -- see
// ../Chaser/CLAUDE.md for why SetParamGroup is never called. Project first
// (which wall), View right after it (which part of the wall), then how each
// slice is sampled, then what happens outside the slices.
constexpr unsigned int PT_PROJECT       = 0;
constexpr unsigned int PT_VIEW          = 1;
constexpr unsigned int PT_SAMPLE_MODE   = 2;
constexpr unsigned int PT_COLOR_MODE    = 3;
constexpr unsigned int PT_SHOW_ORIGINAL = 4;

// Width of the SliceData texture, one column per slice. Same 1024 as
// Chaser/Bumper/Random since Phase C: 1024 x 3 RGBA32F is 48 KB, and OpenGL
// 4.1 core guarantees GL_MAX_TEXTURE_SIZE >= 16384. Slices past it are dropped
// and logged.
constexpr size_t kMaxSlices = 1024;

int RoundToInt( float value )
{
	return static_cast< int >( value + 0.5f );
}

// Shoelace formula on the real (possibly rotated) quad -- never the bbox.
// Slices upload smallest-quad-first because sampler.frag's per-pixel test is
// first-match-wins: a slice nested inside a bigger one must be checked, and
// win, before the bigger one, or it could never show its own colour.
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

// Mapa s shaderji. Razvojna gradnja jih bere iz izvorne mape (SAMPLER_SHADER_DIR), da
// sprememba .frag ne potrebuje ponovne gradnje. Izdajna gradnja
// (-DP6_SHADERS_IN_BUNDLE=ON, scripts/make_release.sh) jih kopira v
// Contents/Resources bundla in jih bere od tam, ker uporabnikov Mac te izvorne
// mape nima: pot do bundla da dladdr na naslovu te funkcije
// (.../Sampler.bundle/Contents/MacOS/Sampler -> .../Sampler.bundle/Contents/Resources).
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
	return SAMPLER_SHADER_DIR;
#endif
}

// Shader sources load from disk at InitGL for a fast dev loop. InitGL runs
// once per instance load, so a shader edit needs the effect removed and
// re-added in Resolume.
std::string LoadShaderFile( const char* filename )
{
	std::ostringstream path;
	path << ShaderDir() << "/" << filename;
	std::ifstream      file( path.str() );
	// Glasno: brez tega se manjkajoca datoteka pokaze le kot neuspel prevod.
	if( !file )
		FFGLLog::LogToHost( ( "Sampler: shader file NOT readable: " + path.str() ).c_str() );
	std::ostringstream contents;
	contents << file.rdbuf();
	return contents.str();
}

const char kGLSLVersion[] = "#version 410 core\n";

// Entry 0 of the View dropdown, always present: every slice minus the
// editor's hidden ones. Same label and meaning as Random's.
const char kAllViewLabel[] = "All";

}// namespace

static CFFGLPluginInfo PluginInfo(
	PluginFactory< SamplerPlugin >,
	"P6SM",                                                                  // Plugin unique ID (max 4 chars) -- P6 prefix keeps clear of the commercial product's IDs
	"Planet 6 Sampler",                                                      // Plugin name (16 chars max, FFGL PluginInfoStruct) -- exactly 16
	2,                                                                       // API major version
	1,                                                                       // API minor version
	1,                                                                       // Plugin major version
	0,                                                                       // Plugin minor version
	FF_EFFECT,                                                               // Plugin type
	"Fills each Advanced Output slice with the colour of the video under it", // Description
	"github.com/gregorkunc/resolume_plugin"                                  // About
);

SamplerPlugin::SamplerPlugin()
{
	SetMinInputs( 1 );
	SetMaxInputs( 1 );

	// Which editor project this instance reads -- only for its hidden slices
	// and views. Entry 0 "Active (editor)" = ChaserSequences.json, the same
	// as every sibling. Repopulated at runtime from the files on disk.
	SetParamInfo( PT_PROJECT, "Project", FF_TYPE_OPTION, static_cast< float >( projectIndex ) );
	SetParamElements( PT_PROJECT, { "Active (editor)" }, { 0.0f }, false );
	// Skrit od 2026-12-08, kot pri Hybrid Constructs: vsaka instanca igra
	// projekt, ki je odprt v urejevalniku (ChaserSequences.json). Parameter
	// ostane na svojem indeksu, da se v shranjenih kompozicijah noben
	// kasnejsi parameter ne premakne; shranjena vrednost se prezre.
	SetParamVisibility( PT_PROJECT, false, false );

	// Which slices get a colour. "All" = every slice minus the hidden ones;
	// the rest are the editor's views, repopulated at runtime.
	SetParamInfo( PT_VIEW, "View", FF_TYPE_OPTION, static_cast< float >( viewIndex ) );
	SetParamElements( PT_VIEW, { kAllViewLabel }, { 0.0f }, false );

	// Where in the slice the colour comes from. Three entries, so Resolume
	// draws it as segments. Average is the default: a single pixel (Center)
	// flickers with every bit of detail or noise that crosses it, and five
	// points spread over the slice are a far steadier read of "its colour".
	SetParamInfo( PT_SAMPLE_MODE, "Sample Mode", FF_TYPE_OPTION, static_cast< float >( sampleMode ) );
	SetParamElements( PT_SAMPLE_MODE, { "Center", "Average", "Blend" }, { 0.0f, 1.0f, 2.0f }, false );

	SetParamInfo( PT_COLOR_MODE, "Color Mode", FF_TYPE_OPTION, static_cast< float >( colorMode ) );
	SetParamElements( PT_COLOR_MODE, { "Color", "Luminance" }, { 0.0f, 1.0f }, false );

	// Off by default: the point of the effect is to replace the picture with
	// the slice colours, and off is also what makes it usable as a layer of
	// its own over the original.
	SetParamInfo( PT_SHOW_ORIGINAL, "Show Original", FF_TYPE_BOOLEAN, showOriginal ? 1.0f : 0.0f );

	// Load both files now rather than on first render -- see
	// ../Chaser/CLAUDE.md ("Both files must load in the CONSTRUCTOR").
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	FFGLLog::LogToHost( "Created Sampler effect" );

	status.Begin( "Sampler" );
}

SamplerPlugin::~SamplerPlugin()
{
}

std::string SamplerPlugin::ResolveScreensetupPath()
{
	const char* home = std::getenv( "HOME" );
	return std::string( home ? home : "" ) + "/Documents/Resolume Arena/Preferences/AdvancedOutput.xml";
}

std::string SamplerPlugin::ResolveSequenceFilePath() const
{
	return SequenceFilePathForProject( selectedProjectName );
}

void SamplerPlugin::ReloadSequenceFileIfChanged()
{
	const std::string resolvedPath = ResolveSequenceFilePath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	const bool needsReparse = ( resolvedPath != lastResolvedSequencePath ) ||
	                          ( fileReadable && ( !lastSequenceReadable || currentMTime != lastSequenceMTime ) );

	if( fileReadable && needsReparse )
	{
		// Sequences and envelopes are parsed (the parser is the verbatim
		// shared copy) and ignored: Sampler lights every slice in the view.
		std::vector< ChaserSequence > ignoredSequences;
		const bool parsed = ParseSequenceFile( resolvedPath, ignoredSequences, hiddenSliceNames, &cachedViews, nullptr );
		if( !parsed )
		{
			hiddenSliceNames.clear();
			cachedViews.clear();
		}
		lastSequenceMTime = currentMTime;
		// Neuspelo branje se v logu loči od veljavne prazne datoteke (prej
		// oboje "loaded 0 ..."). Vedenje ostane isto kot pri prazni datoteki.
		if( parsed )
			FFGLLog::LogToHost( ( "Sampler: " + std::to_string( hiddenSliceNames.size() ) + " hidden slice(s), " +
			                      std::to_string( cachedViews.size() ) + " view(s) from " + resolvedPath )
			                        .c_str() );
		else
			FFGLLog::LogToHost( ( "Sampler: sequence file PARSE FAILED: " + resolvedPath +
			                      " -- no views or hidden list (same as an empty file)" )
			                        .c_str() );
		UpdateViewDropdownIfChanged();
	}
	else if( !fileReadable && ( lastSequenceReadable || !sequenceCheckedOnce ) )
	{
		// No file is normal for Sampler (it needs nothing from it), so this
		// only clears; "All" then simply means every slice.
		hiddenSliceNames.clear();
		cachedViews.clear();
		UpdateViewDropdownIfChanged();
	}

	lastResolvedSequencePath = resolvedPath;
	lastSequenceReadable     = fileReadable;
	sequenceCheckedOnce      = true;
}

// "All" first, then the file's views in file order. Pinned by NAME, and a
// placeholder-only list never overwrites the remembered view -- the same rules
// as Random's View, for the same reasons.
void SamplerPlugin::UpdateViewDropdownIfChanged()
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

const ChaserView* SamplerPlugin::SelectedView() const
{
	if( viewIndex > 0 && static_cast< size_t >( viewIndex - 1 ) < cachedViews.size() )
		return &cachedViews[ static_cast< size_t >( viewIndex - 1 ) ];
	return nullptr;
}

void SamplerPlugin::ReloadScreensetupIfChanged()
{
	const std::string resolvedPath = ResolveScreensetupPath();

	std::error_code ec;
	auto            currentMTime = std::filesystem::last_write_time( resolvedPath, ec );
	const bool      fileReadable = !ec;

	// When AdvancedOutput.xml is only a `presetFile` pointer, editing the
	// setup in Arena rewrites the *preset* and leaves the pointer alone.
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
			FFGLLog::LogToHost( ( "Sampler: screensetup PARSE FAILED: " + geometryPath +
			                      " -- 0 slices, the clip passes through unmasked" )
			                        .c_str() );
		}
		else if( !missingPreset.presetName.empty() )
		{
			std::string dirs;
			for( const std::string& tried : missingPreset.triedPaths )
				dirs += ( dirs.empty() ? "" : ", " ) + tried;
			FFGLLog::LogToHost( ( "Sampler: preset '" + missingPreset.presetName + "' (presetFile in " + resolvedPath +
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
		FFGLLog::LogToHost( ( "Sampler: loaded " + std::to_string( allSlicesFromFile.size() ) + " slice(s) from " + geometryPath ).c_str() );
	}
	else if( !fileReadable && ( lastXmlReadable || !xmlCheckedOnce ) )
	{
		allSlicesFromFile.clear();
		missingPresetPaths.clear();
		missingPresetMTimes.clear();
		FFGLLog::LogToHost( ( "Sampler: screensetup file NOT readable: " + resolvedPath ).c_str() );
	}

	lastResolvedXmlPath = resolvedPath;
	lastXmlReadable     = fileReadable;
	xmlCheckedOnce      = true;
}

FFResult SamplerPlugin::InitGL( const FFGLViewportStruct* vp )
{
	std::string vertexSource   = kGLSLVersion + LoadShaderFile( "sampler.vert" );
	std::string fragmentSource = kGLSLVersion + LoadShaderFile( "sampler.frag" );

	// Enkrat ob nalaganju instance, kot v Wiper/Tiler/ChaserBlend: velikosti
	// shaderjev povedo, ali se je datoteka sploh prebrala (le dolžina vrstice
	// kGLSLVersion = datoteke ni), saj spodnji "InitGL FAILED" pove le, da
	// prevajanje ni uspelo.
	{
		char buf[ 256 ];
		std::snprintf( buf, sizeof( buf ), "Sampler: InitGL -- vert %zu bytes, frag %zu bytes, viewport %ux%u",
		               vertexSource.size(), fragmentSource.size(),
		               vp ? vp->width : 0u, vp ? vp->height : 0u );
		FFGLLog::LogToHost( buf );
	}

	if( !shader.Compile( vertexSource.c_str(), fragmentSource.c_str() ) )
	{
		FFGLLog::LogToHost( "Sampler: InitGL FAILED -- shader compile/link" );
		DeInitGL();
		return FF_FAIL;
	}
	if( !quad.Initialise() )
	{
		FFGLLog::LogToHost( "Sampler: InitGL FAILED -- screen quad init" );
		DeInitGL();
		return FF_FAIL;
	}

	// kMaxSlices wide, 3 rows (v0/v1, v2/v3, bounding box) -- see
	// sampler.frag for the layout. NEAREST + texelFetch: no interpolation
	// ever touches these values.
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

	FFGLLog::LogToHost( "Sampler: InitGL OK" );
	sliceGrid.InitGL();
	return CFFGLPlugin::InitGL( vp );
}

FFResult SamplerPlugin::ProcessOpenGL( ProcessOpenGLStruct* pGL )
{
	std::lock_guard< std::recursive_mutex > stateLock( stateMutex );
	// Before the input-texture check: keeping the files live must not depend
	// on there being a frame to draw (../Chaser/CLAUDE.md).
	ReloadScreensetupIfChanged();
	ReloadSequenceFileIfChanged();

	if( pGL->numInputTextures < 1 || pGL->inputTextures[ 0 ] == nullptr )
		return FF_FAIL;

	const FFGLTextureStruct& inputTexture = *pGL->inputTextures[ 0 ];

	// Which slices get a colour: "All" = every slice minus the hidden ones; a
	// custom view REPLACES that filter (hidden is not applied on top), the
	// same rule as Random. Slices outside are dropped entirely, so they are
	// out of the hit test too. Looked up through a hash set rather than a
	// linear find per slice, which mattered at 1024 slices.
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
	if( view && byArea.empty() && !allSlicesFromFile.empty() )
	{
		if( lastEmptyViewWarned != view->name )
		{
			lastEmptyViewWarned = view->name;
			FFGLLog::LogToHost( ( "Sampler: view '" + view->name + "' matches none of the loaded slices; no slice is drawn" ).c_str() );
		}
	}
	else
	{
		lastEmptyViewWarned.clear();
	}
	// Enako za "All", ko so vse naložene rezine skrite ("Hide all"): to mora
	// izgledati, kot da je skrita vsaka rezina posebej (vsak piksel gre po
	// poti "izven vseh rezin", Show Original odloči), nikoli kot passthrough
	// "nič naloženo". Prehod v log enkrat. drawNothing pokrije oba primera;
	// "All" brez naloženih rezin ostane passthrough.
	const bool allSlicesHidden = !view && byArea.empty() && !allSlicesFromFile.empty();
	if( allSlicesHidden != allHiddenLogged )
	{
		allHiddenLogged = allSlicesHidden;
		FFGLLog::LogToHost( allSlicesHidden
		                        ? ( "Sampler: all " + std::to_string( allSlicesFromFile.size() ) +
		                            " loaded slices are hidden in the editor; no slice is drawn" )
		                              .c_str()
		                        : ( view ? "Sampler: view '" + view->name + "' selected (left All with every slice hidden); " +
		                                             std::to_string( byArea.size() ) + " slice(s) in it"
		                                       : allSlicesFromFile.empty() ? std::string( "Sampler: no slices loaded any more (were all hidden)" )
		                                                                   : std::string( "Sampler: slices visible again (no longer all hidden)" ) )
		                              .c_str() );
	}
	const bool drawNothing = byArea.empty() && ( view || allSlicesHidden );
	if( byArea.size() > kMaxSlices )
	{
		if( lastTruncatedFrom != byArea.size() )
		{
			lastTruncatedFrom = byArea.size();
			FFGLLog::LogToHost( ( "Sampler: " + std::to_string( byArea.size() ) + " visible slices, only the first " +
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

	// The Sequence Editor's monitor, at most once a second. Sampler plays no
	// sequence, so only what it does have: project, view and slice count.
	if( status.Due() )
	{
		status.Add( "project", selectedProjectName );
		status.Add( "view", StatusWriter::Pick( lastViewDropdownNames, viewIndex ) );
		status.Add( "slices", totalSlots );
		// Samo ko velja: monitor tako loči "0 rezin, ker so vse skrite" od
		// "0 rezin, nič naloženo".
		if( allSlicesHidden )
			status.Add( "allHidden", 1 );
		status.Add( "geometryFile", lastGeometryPath );
		status.Commit();
	}

	ScopedShaderBinding shaderBinding( shader.GetGLID() );

	if( totalSlots > 0 )
	{
		std::vector< float > rowVerts01( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowVerts23( static_cast< size_t >( totalSlots ) * 4 );
		std::vector< float > rowBounds( static_cast< size_t >( totalSlots ) * 4 );
		for( int i = 0; i < totalSlots; ++i )
		{
			const SliceInfo& s = *byArea[ static_cast< size_t >( i ) ].second;
			const size_t     o = static_cast< size_t >( i ) * 4;

			rowVerts01[ o + 0 ] = s.x0;
			rowVerts01[ o + 1 ] = s.y0;
			rowVerts01[ o + 2 ] = s.x1;
			rowVerts01[ o + 3 ] = s.y1;

			rowVerts23[ o + 0 ] = s.x2;
			rowVerts23[ o + 1 ] = s.y2;
			rowVerts23[ o + 2 ] = s.x3;
			rowVerts23[ o + 3 ] = s.y3;

			// From the real four vertices, not the parser's minX..maxY, so
			// the box can never disagree with the quad it is meant to bound.
			rowBounds[ o + 0 ] = std::min( { s.x0, s.x1, s.x2, s.x3 } );
			rowBounds[ o + 1 ] = std::min( { s.y0, s.y1, s.y2, s.y3 } );
			rowBounds[ o + 2 ] = std::max( { s.x0, s.x1, s.x2, s.x3 } );
			rowBounds[ o + 3 ] = std::max( { s.y0, s.y1, s.y2, s.y3 } );
		}

		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts01.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, totalSlots, 1, GL_RGBA, GL_FLOAT, rowVerts23.data() );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, totalSlots, 1, GL_RGBA, GL_FLOAT, rowBounds.data() );
		sliceGrid.Update( SliceGrid::Reject::BoundingBox, rowVerts01.data(), rowVerts23.data(), rowBounds.data(), totalSlots,
		                  static_cast< int >( currentViewport.width ), static_cast< int >( currentViewport.height ) );
		glActiveTexture( GL_TEXTURE0 );
	}
	else if( drawNothing )
	{
		// (Isto velja za "All" z vsemi rezinami skritimi, glej drawNothing.)
		// A custom view that matches no slice must draw NO slice. With
		// SliceCount 0 the shader passes the whole clip through -- right when
		// nothing loaded at all, wrong here: an empty view picked mid-show
		// would flash the full clip onto the wall. One column with an
		// inside-out bounding box (min > max) is rejected by every pixel, so
		// every pixel takes the ordinary "outside every slice" path and Show
		// Original still decides what is there. Same trick as Outliner/Tiler.
		const float nothing[ 4 ]  = { 0.0f, 0.0f, 0.0f, 0.0f };
		const float noBounds[ 4 ] = { 1.0e30f, 1.0e30f, -1.0e30f, -1.0e30f };
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, sliceDataTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 1, 1, 1, GL_RGBA, GL_FLOAT, nothing );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 2, 1, 1, GL_RGBA, GL_FLOAT, noBounds );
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
	shader.Set( "SampleMode", sampleMode );
	shader.Set( "ColorMode", colorMode );
	shader.Set( "ShowOriginal", showOriginal ? 1.0f : 0.0f );

	sliceGrid.Bind( shader.GetGLID() );
	quad.Draw();
	sliceGrid.Unbind();

	// Hand the context back in its default state.
	glActiveTexture( GL_TEXTURE1 );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glActiveTexture( GL_TEXTURE0 );

	return FF_SUCCESS;
}

FFResult SamplerPlugin::DeInitGL()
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

FFResult SamplerPlugin::SetFloatParameter( unsigned int dwIndex, float value )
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
		// Only a real list may change the remembered name.
		if( lastViewDropdownNames.size() > 1 && viewIndex >= 0 && viewIndex < static_cast< int >( lastViewDropdownNames.size() ) )
			lastSelectedViewName = viewIndex > 0 ? lastViewDropdownNames[ static_cast< size_t >( viewIndex ) ] : std::string();
		break;
	case PT_SAMPLE_MODE:
		sampleMode = std::min( std::max( RoundToInt( value ), 0 ), 2 );
		break;
	case PT_COLOR_MODE:
		colorMode = std::min( std::max( RoundToInt( value ), 0 ), 1 );
		break;
	case PT_SHOW_ORIGINAL:
		showOriginal = value != 0.0f;
		break;
	default:
	{
		// Never FF_FAIL: the SDK deletes the whole instance (and so never
		// calls InitGL) if any parameter setter fails.
		char buf[ 128 ];
		std::snprintf( buf, sizeof( buf ), "Sampler: ignoring unknown float param index %u", dwIndex );
		FFGLLog::LogToHost( buf );
		break;
	}
	}
	return FF_SUCCESS;
}

float SamplerPlugin::GetFloatParameter( unsigned int index )
{
	switch( index )
	{
	case PT_PROJECT:
		return 0.0f;
	case PT_VIEW:
		return static_cast< float >( viewIndex );
	case PT_SAMPLE_MODE:
		return static_cast< float >( sampleMode );
	case PT_COLOR_MODE:
		return static_cast< float >( colorMode );
	case PT_SHOW_ORIGINAL:
		return showOriginal ? 1.0f : 0.0f;
	}
	return 0.0f;
}
