#include "ScreenSetupParser.h"
#include <tinyxml2.h>
#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <iterator>

namespace
{
// Preferences/AdvancedOutput.xml is <ScreenSetup> at the root, but a *saved*
// screen setup preset wraps the same content in an <XmlState name="...">
// envelope. Search for the element instead of assuming a depth, so both
// shapes parse.
tinyxml2::XMLElement* FindScreenSetupElement( tinyxml2::XMLElement* el )
{
	if( !el )
		return nullptr;
	if( std::string( el->Name() ) == "ScreenSetup" )
		return el;
	for( tinyxml2::XMLElement* child = el->FirstChildElement(); child; child = child->NextSiblingElement() )
	{
		if( tinyxml2::XMLElement* hit = FindScreenSetupElement( child ) )
			return hit;
	}
	return nullptr;
}

// Where Resolume keeps screen setups saved from the dropdown in the top
// left of the Advanced Output window. Both known locations are tried: Arena
// 7 uses "Presets/Advanced Output", while resolume.com's own docs still
// document the Arena 5 "presets/screensetup" path.
//
// outTried (neobvezno) dobi vse preizkusene poti, da klicatelj lahko pove,
// kje je iskal, ko preseta ni nikjer.
std::string ResolvePresetPath( const std::string& presetName, std::vector< std::string >* outTried = nullptr )
{
	const char*       home = std::getenv( "HOME" );
	const std::string base = std::string( home ? home : "" ) + "/Documents/Resolume Arena/Presets/";

	const std::string candidates[] = {
		base + "Advanced Output/" + presetName + ".xml",
		base + "screensetup/" + presetName + ".xml",
	};

	if( outTried )
		outTried->assign( std::begin( candidates ), std::end( candidates ) );
	for( const std::string& candidate : candidates )
	{
		tinyxml2::XMLDocument probe;
		if( probe.LoadFile( candidate.c_str() ) == tinyxml2::XML_SUCCESS )
			return candidate;
	}
	return std::string();
}

// Extracts the Slice's human-readable name from its Params/Param[name=Name]
// child, mirroring how Resolume stores every named field in this XML.
// Falls back to a generic label if the Param is missing/malformed -- a
// slice with no readable name is still usable, just harder to pick out in
// Custom Pattern / the sequence editor.
std::string ExtractSliceName( tinyxml2::XMLElement* sliceEl )
{
	if( tinyxml2::XMLElement* paramsEl = sliceEl->FirstChildElement( "Params" ) )
	{
		for( tinyxml2::XMLElement* paramEl = paramsEl->FirstChildElement( "Param" ); paramEl;
		     paramEl                        = paramEl->NextSiblingElement( "Param" ) )
		{
			const char* n = paramEl->Attribute( "name" );
			if( n && std::string( n ) == "Name" )
			{
				const char* v = paramEl->Attribute( "value" );
				if( v && v[ 0 ] != '\0' )
					return v;
				break;
			}
		}
	}
	return "Slice";
}
}// namespace

bool ParseScreenSetupXml( const std::string& path, std::vector< SliceInfo >& outSlices, float& outCompWidth, float& outCompHeight, std::string* outGeometryPath, MissingPresetInfo* outMissingPreset )
{
	outSlices.clear();
	outCompWidth  = 0.0f;
	outCompHeight = 0.0f;
	if( outGeometryPath )
		*outGeometryPath = path;
	if( outMissingPreset )
		*outMissingPreset = MissingPresetInfo();

	tinyxml2::XMLDocument doc;
	if( doc.LoadFile( path.c_str() ) != tinyxml2::XML_SUCCESS )
		return false;

	tinyxml2::XMLElement* root = FindScreenSetupElement( doc.RootElement() );
	if( !root )
		root = doc.RootElement();
	if( !root )
		return false;

	tinyxml2::XMLElement* screensEl = root->FirstChildElement( "screens" );

	// The moment you load a *named* screen setup in Arena, Preferences/
	// AdvancedOutput.xml collapses to a ~220-byte pointer:
	//
	//   <ScreenSetup name="ScreenSetup" presetFile="Test slices">
	//     <versionInfo .../>
	//   </ScreenSetup>
	//
	// No <screens>, no geometry -- that now lives in the preset file. Not
	// following this made every plugin silently see zero slices as soon as
	// the user started keeping one saved setup per show, which looks exactly
	// like the plugin being broken.
	//
	// Only followed when this file has nothing of its own: an unsaved,
	// edited setup carries the real <screens> and must win over a stale
	// presetFile name.
	if( !screensEl )
	{
		const char* presetName = root->Attribute( "presetFile" );
		if( presetName && presetName[ 0 ] != '\0' )
		{
			std::vector< std::string > tried;
			const std::string          presetPath = ResolvePresetPath( presetName, &tried );
			// One hop only: a preset file carries <screens>, so it can never
			// send us round again.
			if( !presetPath.empty() && presetPath != path )
				return ParseScreenSetupXml( presetPath, outSlices, outCompWidth, outCompHeight, outGeometryPath );
			// Preseta ni nikjer: obnasanje ostane enako (prazen seznam, true),
			// le razlog gre klicatelju, da 0 rezin ni videti kot veljavna stena.
			if( presetPath.empty() && outMissingPreset )
			{
				outMissingPreset->presetName = presetName;
				outMissingPreset->triedPaths = tried;
			}
		}
	}

	if( tinyxml2::XMLElement* sizeEl = root->FirstChildElement( "CurrentCompositionTextureSize" ) )
	{
		double w = 0.0, h = 0.0;
		sizeEl->QueryDoubleAttribute( "width", &w );
		sizeEl->QueryDoubleAttribute( "height", &h );
		outCompWidth  = static_cast< float >( w );
		outCompHeight = static_cast< float >( h );
	}

	if( !screensEl )
		return true;// valid file, just no <screens> -> empty list, not an error

	for( tinyxml2::XMLElement* screenEl = screensEl->FirstChildElement( "Screen" ); screenEl;
	     screenEl                       = screenEl->NextSiblingElement( "Screen" ) )
	{
		const char* screenNameAttr = screenEl->Attribute( "name" );
		std::string screenName     = screenNameAttr ? screenNameAttr : "";

		tinyxml2::XMLElement* layersEl = screenEl->FirstChildElement( "layers" );
		if( !layersEl )
			continue;// malformed Screen -> skip it, keep going

		for( tinyxml2::XMLElement* sliceEl = layersEl->FirstChildElement( "Slice" ); sliceEl;
		     sliceEl                       = sliceEl->NextSiblingElement( "Slice" ) )
		{
			tinyxml2::XMLElement* rectEl = sliceEl->FirstChildElement( "InputRect" );
			if( !rectEl )
				continue;// malformed Slice -> skip it, keep going

			float  vx[ 4 ] = { 0.0f, 0.0f, 0.0f, 0.0f };
			float  vy[ 4 ] = { 0.0f, 0.0f, 0.0f, 0.0f };
			float  minX = FLT_MAX, minY = FLT_MAX, maxX = -FLT_MAX, maxY = -FLT_MAX;
			int    validVertexCount = 0;
			for( tinyxml2::XMLElement* vEl = rectEl->FirstChildElement( "v" ); vEl && validVertexCount < 4;
			     vEl                       = vEl->NextSiblingElement( "v" ) )
			{
				double x = 0.0, y = 0.0;
				bool   okX = vEl->QueryDoubleAttribute( "x", &x ) == tinyxml2::XML_SUCCESS;
				bool   okY = vEl->QueryDoubleAttribute( "y", &y ) == tinyxml2::XML_SUCCESS;
				if( !okX || !okY )
					continue;// non-numeric vertex -> skip just this vertex
				vx[ validVertexCount ] = static_cast< float >( x );
				vy[ validVertexCount ] = static_cast< float >( y );
				minX                   = std::min( minX, vx[ validVertexCount ] );
				maxX                   = std::max( maxX, vx[ validVertexCount ] );
				minY                   = std::min( minY, vy[ validVertexCount ] );
				maxY                   = std::max( maxY, vy[ validVertexCount ] );
				++validVertexCount;
			}
			if( validVertexCount < 3 )
				continue;// not enough geometry -> skip this slice entirely

			SliceInfo info;
			info.screenName = screenName;
			info.sliceName  = ExtractSliceName( sliceEl );
			info.minX       = minX;
			info.minY       = minY;
			info.maxX       = maxX;
			info.maxY       = maxY;

			if( validVertexCount == 4 )
			{
				// The common, well-formed case: keep the real (possibly
				// rotated) quad in its original vertex order.
				info.x0 = vx[ 0 ];
				info.y0 = vy[ 0 ];
				info.x1 = vx[ 1 ];
				info.y1 = vy[ 1 ];
				info.x2 = vx[ 2 ];
				info.y2 = vy[ 2 ];
				info.x3 = vx[ 3 ];
				info.y3 = vy[ 3 ];
			}
			else
			{
				// Exactly 3 valid vertices (one was non-numeric): can't
				// trust a rotated quad reconstructed from 3 points, so
				// degrade to the axis-aligned bounding box as the 4th
				// corner is unknown -- same "skip to something safe rather
				// than guess" fallback spirit as the rest of this parser.
				info.x0 = minX;
				info.y0 = minY;
				info.x1 = maxX;
				info.y1 = minY;
				info.x2 = maxX;
				info.y2 = maxY;
				info.x3 = minX;
				info.y3 = maxY;
			}

			outSlices.push_back( info );
		}
	}

	return true;
}
