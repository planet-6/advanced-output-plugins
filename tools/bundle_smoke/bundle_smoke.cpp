// Dimni preizkus ze zgrajenih .bundle datotek, tako kot jih nalozi Arena:
// dlopen bundla, plugMain prek C vmesnika FFGL (brez izvorne kode vticnika),
// InitGL v CGL kontekstu, nekaj slicic ProcessOpenGL in pregled dnevnika.
// Namenjen izdajnim bundlom (scripts/make_release.sh), ki berejo shaderje iz
// Contents/Resources: ce jih tam ni, InitGL pade in preizkus to pove.
//
// Uporaba (prek bundle_smoke.sh):
//   bundle_smoke --scratch DIR [-v] BUNDLE [BUNDLE ...]
// --scratch DIR: tja gre lazni HOME z majhno steno (AdvancedOutput.xml,
// ChaserSequences.json), da vticnik nikoli ne bere pravih nastavitev.
// Vsi bundli se nalozijo v isti proces (RTLD_LOCAL), kot v Arena.
//
// Bundle je uspesen, ce: se nalozi, FF_GET_INFO vrne ID in ime, je
// FF_INITIALISE_V2 in FF_INSTANTIATE_GL uspesen, vseh 30 klicev
// FF_PROCESS_OPENGL vrne FF_SUCCESS, dnevnik vsebuje "InitGL OK" in
// "loaded 12 slice(s)" ter nobenega "FAILED" ali "NOT readable".
// Delez osvetljenih pikslov se samo izpise: Bumper brez Next ali Wiper med
// dvema korakoma sta lahko upraviceno temna.
#include <ffgl/FFGL.h>

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace
{
const int kW = 1280, kH = 720;
const int kSlices = 12;// mreza 4 x 3
const int kFrames = 30;

std::vector< std::string > g_log;
bool                       g_verbose = false;

void LogCallback( char* msg )
{
	if( msg == nullptr )
		return;
	g_log.emplace_back( msg );
	if( g_verbose )
		std::printf( "    log: %s\n", msg );
}

bool WriteWall( const std::string& home )
{
	const std::string prefs = home + "/Documents/Resolume Arena/Preferences";
	const std::string cmd   = "mkdir -p \"" + prefs + "\"";
	if( std::system( cmd.c_str() ) != 0 )
		return false;
	std::ofstream x( prefs + "/AdvancedOutput.xml" );
	x << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<ScreenSetup name=\"ScreenSetup\">\n";
	x << "<CurrentCompositionTextureSize width=\"" << kW << "\" height=\"" << kH << "\"/>\n<screens>\n";
	x << "<Screen name=\"Smoke\"><layers>\n";
	const int cols = 4, rows = 3;
	for( int i = 0; i < kSlices; ++i )
	{
		const float x0 = ( i % cols ) * ( kW / cols ) + 10.0f, y0 = ( i / cols ) * ( kH / rows ) + 10.0f;
		const float x1 = x0 + kW / cols - 20.0f, y1 = y0 + kH / rows - 20.0f;
		x << "<Slice><Params><Param name=\"Name\" value=\"S" << i << "\"/></Params><InputRect>";
		x << "<v x=\"" << x0 << "\" y=\"" << y0 << "\"/><v x=\"" << x1 << "\" y=\"" << y0 << "\"/>";
		x << "<v x=\"" << x1 << "\" y=\"" << y1 << "\"/><v x=\"" << x0 << "\" y=\"" << y1 << "\"/>";
		x << "</InputRect></Slice>\n";
	}
	x << "</layers></Screen>\n</screens>\n</ScreenSetup>\n";
	x.close();
	// Zaporedje s stirimi koraki po tri rezine.
	std::ofstream j( prefs + "/ChaserSequences.json" );
	j << "{\n  \"sequences\": [\n    { \"name\": \"Smoke\", \"steps\": [";
	for( int k = 0; k < 4; ++k )
		j << ( k ? ", " : "" ) << "[\"S" << k << "\", \"S" << k + 4 << "\", \"S" << k + 8 << "\"]";
	j << "] }\n  ],\n  \"hiddenSlices\": []\n}\n";
	j.close();
	return !x.fail() && !j.fail();
}

GLuint MakeInput( int variant )
{
	std::vector< std::uint8_t > px( static_cast< size_t >( kW ) * kH * 4 );
	for( int y = 0; y < kH; ++y )
		for( int x = 0; x < kW; ++x )
		{
			std::uint8_t* p = &px[ ( static_cast< size_t >( y ) * kW + x ) * 4 ];
			p[ 0 ]          = static_cast< std::uint8_t >( 255 * x / kW );
			p[ 1 ]          = static_cast< std::uint8_t >( variant ? 64 : 255 - 255 * y / kH );
			p[ 2 ]          = static_cast< std::uint8_t >( variant ? 255 : 128 );
			p[ 3 ]          = 255;
		}
	GLuint tex = 0;
	glGenTextures( 1, &tex );
	glBindTexture( GL_TEXTURE_2D, tex );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return tex;
}

bool LogHas( size_t from, const char* needle )
{
	for( size_t i = from; i < g_log.size(); ++i )
		if( g_log[ i ].find( needle ) != std::string::npos )
			return true;
	return false;
}

std::string TypeName( FFUInt32 t )
{
	return t == FF_EFFECT ? "effect" : t == FF_MIXER ? "mixer" : t == FF_SOURCE ? "source" : "type " + std::to_string( t );
}

// En bundle; vrne true, ce je vse v redu.
bool Smoke( const std::string& bundlePath, GLuint fbo, GLuint inA, GLuint inB )
{
	const size_t logStart = g_log.size();
	std::string  name     = bundlePath;
	while( !name.empty() && name.back() == '/' )
		name.pop_back();
	const std::string base = name.substr( name.rfind( '/' ) + 1 );
	const std::string stem = base.substr( 0, base.rfind( ".bundle" ) );
	const std::string bin  = name + "/Contents/MacOS/" + stem;

	void* lib = dlopen( bin.c_str(), RTLD_NOW | RTLD_LOCAL );
	if( lib == nullptr )
	{
		std::printf( "FAIL %s: dlopen: %s\n", base.c_str(), dlerror() );
		return false;
	}
	auto plugMainFn = reinterpret_cast< FF_Main_FuncPtr >( dlsym( lib, "plugMain" ) );
	auto setLogFn   = reinterpret_cast< FF_SetLogCallback_FuncPtr >( dlsym( lib, "SetLogCallback" ) );
	if( plugMainFn == nullptr || setLogFn == nullptr )
	{
		std::printf( "FAIL %s: plugMain or SetLogCallback not exported\n", base.c_str() );
		return false;
	}
	setLogFn( &LogCallback );

	FFMixed zero;
	zero.UIntValue = 0;
	const auto* info = static_cast< const PluginInfoStruct* >( plugMainFn( FF_GET_INFO, zero, nullptr ).PointerValue );
	if( info == nullptr )
	{
		std::printf( "FAIL %s: FF_GET_INFO returned null\n", base.c_str() );
		return false;
	}
	const std::string id( info->PluginUniqueID, 4 );
	std::string       title( info->PluginName, 16 );
	title = title.substr( 0, title.find( '\0' ) );
	while( !title.empty() && title.back() == ' ' )
		title.pop_back();
	const bool mixer = info->PluginType == FF_MIXER;

	if( plugMainFn( FF_INITIALISE_V2, zero, nullptr ).UIntValue != FF_SUCCESS )
	{
		std::printf( "FAIL %s: FF_INITIALISE_V2\n", base.c_str() );
		return false;
	}
	const FFUInt32 numParams = plugMainFn( FF_GET_NUM_PARAMETERS, zero, nullptr ).UIntValue;

	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glViewport( 0, 0, kW, kH );
	FFGLViewportStruct vp = { 0, 0, static_cast< GLuint >( kW ), static_cast< GLuint >( kH ) };
	FFMixed            arg;
	arg.PointerValue      = &vp;
	void* instance        = plugMainFn( FF_INSTANTIATE_GL, arg, nullptr ).PointerValue;
	if( instance == nullptr || instance == reinterpret_cast< void* >( static_cast< uintptr_t >( FF_FAIL ) ) )
	{
		std::printf( "FAIL %s: FF_INSTANTIATE_GL (InitGL) failed\n", base.c_str() );
		for( size_t i = logStart; i < g_log.size(); ++i )
			std::printf( "    log: %s\n", g_log[ i ].c_str() );
		return false;
	}

	FFGLTextureStruct  texA = { static_cast< FFUInt32 >( kW ), static_cast< FFUInt32 >( kH ), static_cast< FFUInt32 >( kW ), static_cast< FFUInt32 >( kH ), inA };
	FFGLTextureStruct  texB = { static_cast< FFUInt32 >( kW ), static_cast< FFUInt32 >( kH ), static_cast< FFUInt32 >( kW ), static_cast< FFUInt32 >( kH ), inB };
	FFGLTextureStruct* list[ 2 ] = { &texA, &texB };
	ProcessOpenGLStruct gl       = { mixer ? 2u : 1u, list, fbo };
	int                 failedFrames = 0;
	for( int f = 0; f < kFrames; ++f )
	{
		double t = f / 60.0;
		arg.PointerValue = &t;
		plugMainFn( FF_SET_TIME, arg, instance );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glViewport( 0, 0, kW, kH );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		glClear( GL_COLOR_BUFFER_BIT );
		arg.PointerValue = &gl;
		if( plugMainFn( FF_PROCESS_OPENGL, arg, instance ).UIntValue != FF_SUCCESS )
			++failedFrames;
	}
	glFinish();

	std::vector< std::uint8_t > px( static_cast< size_t >( kW ) * kH * 4 );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glReadPixels( 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	size_t lit = 0;
	for( size_t i = 0; i < px.size(); i += 4 )
		if( px[ i ] > 8 || px[ i + 1 ] > 8 || px[ i + 2 ] > 8 )
			++lit;

	plugMainFn( FF_DEINSTANTIATE_GL, zero, instance );
	plugMainFn( FF_DEINITIALISE, zero, nullptr );
	const GLenum glErr = glGetError();

	std::string why;
	if( failedFrames )
		why += " ProcessOpenGL failed " + std::to_string( failedFrames ) + "x;";
	if( !LogHas( logStart, "InitGL OK" ) )
		why += " no 'InitGL OK' in log;";
	if( !LogHas( logStart, ( "loaded " + std::to_string( kSlices ) + " slice(s)" ).c_str() ) )
		why += " geometry of the fake wall not loaded;";
	if( LogHas( logStart, "FAILED" ) || LogHas( logStart, "NOT readable" ) )
		why += " FAILED / NOT readable in log;";
	if( glErr != GL_NO_ERROR )
		why += " GL error 0x" + std::to_string( glErr ) + ";";
	const double litPct = 100.0 * lit / ( static_cast< double >( kW ) * kH );
	std::printf( "%s %-22s %s \"%s\" %s, %u params, lit %.1f%%%s\n", why.empty() ? "OK  " : "FAIL", base.c_str(), id.c_str(),
	             title.c_str(), TypeName( info->PluginType ).c_str(), numParams, litPct, why.c_str() );
	if( !why.empty() && !g_verbose )
		for( size_t i = logStart; i < g_log.size(); ++i )
			std::printf( "    log: %s\n", g_log[ i ].c_str() );
	return why.empty();
}
}// namespace

int main( int argc, char** argv )
{
	std::string                scratch;
	std::vector< std::string > bundles;
	for( int i = 1; i < argc; ++i )
	{
		const std::string a = argv[ i ];
		if( a == "--scratch" && i + 1 < argc )
			scratch = argv[ ++i ];
		else if( a == "-v" )
			g_verbose = true;
		else
			bundles.push_back( a );
	}
	if( scratch.empty() || bundles.empty() )
	{
		std::printf( "usage: bundle_smoke --scratch DIR [-v] BUNDLE [BUNDLE ...]\n" );
		return 2;
	}
	const std::string home = scratch + "/home";
	if( !WriteWall( home ) )
	{
		std::printf( "cannot write the fake HOME in %s\n", home.c_str() );
		return 2;
	}
	// Pred prvim dlopen: vticniki berejo HOME ob vsakem klicu, nikoli pravega.
	setenv( "HOME", home.c_str(), 1 );

	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
		kCGLPFAAccelerated,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj pix  = nullptr;
	GLint             npix = 0;
	CGLContextObj     ctx  = nullptr;
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
	{
		std::printf( "cannot create a GL 4.1 core context\n" );
		return 1;
	}
	CGLSetCurrentContext( ctx );

	GLuint outTex = 0, fbo = 0;
	glGenTextures( 1, &outTex );
	glBindTexture( GL_TEXTURE_2D, outTex );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, kW, kH, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, outTex, 0 );
	if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
	{
		std::printf( "FBO incomplete\n" );
		return 1;
	}
	const GLuint inA = MakeInput( 0 ), inB = MakeInput( 1 );

	int failures = 0;
	for( const std::string& b : bundles )
		if( !Smoke( b, fbo, inA, inB ) )
			++failures;

	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( ctx );
	std::printf( "%d of %zu bundles OK\n", static_cast< int >( bundles.size() ) - failures, bundles.size() );
	return failures ? 1 : 0;
}
