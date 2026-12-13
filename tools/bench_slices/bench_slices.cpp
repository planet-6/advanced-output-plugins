// Offscreen bench in primerjava izhoda za vticnike, ki berejo Advanced Output
// (Chaser, Bumper, Random, Outliner, Tiler, Sampler, Wiper, Delayer, tri
// slice blende; MaskBlend samo za primerjavo). Prevede ga tools/bench_slices/
// bench.sh skupaj z izvorno kodo enega vticnika (PLUGIN_CLASS, PLUGIN_HEADER).
//
// Kaj naredi:
//  * v lazni HOME (scratch mapa) zapise sinteticen AdvancedOutput.xml
//    (privzeto ~200 rezin: mreza z luknjami, gnezdeni kvadrati, zasukane
//    rezine; namerno NI navpicno simetricen) in ChaserSequences.json;
//  * ura je lazna: std::chrono::steady_clock::now() je spodaj definiran na
//    novo in tece tocno 1/60 s na slicico, zato sta dva zagona (stara in nova
//    gradnja) bit za bitom ponovljiva, tudi za Bumper/Random/Delayer/Wiper/
//    Outliner/Tiler, ki uporabljajo uro;
//  * glavna meritev je stenski cas (wall): slicice gredo ena za drugo v
//    izmenicni izhodni FBO, glFinish sele po bloku 12 slicic, wall ms na
//    slicico = mediana cez bloke (privzeto 40, --blocks N). Med merjenjem ni
//    poizvedb GL_TIME_ELAPSED: na M3 Pro (Apple GL nad Metalom) poizvedba
//    razbije delo in meri narobe (glej CLAUDE.md v korenu). Poleg tega CPU
//    ms samega klica ProcessOpenGL (mediana cez vse slicice blokov) in
//    pomnilnik (phys_footprint procesa). --gpuquery doda se staro stevilko
//    (GPU pred vsako slicico prazen, poizvedba okoli ene slicice), oznaceno
//    kot nezanesljivo; samo za primerjavo s starimi zapisi;
//  * --hash izpise FNV-1a 64 izhoda vsakega scenarija (privzeti +
//    psevdonakljucni parametri), RGBA8 ali RGBA32F (--float), brez pisanja na
//    disk; enak hash = bit za bitom enak izhod. --dump DIR namesto tega zapise
//    surove slike (4K float je 133 MB na sliko, zato le za posamezen primer),
//    --compare A B primerja dve taki mapi in izpise najvecjo absolutno razliko.
//  * --host M1,M2,... ponovi vse se v drugacnem stanju GL gostitelja (blend,
//    viewport, viewportcorner, scissor, scissorfull, mask; glej HostMode
//    spodaj): cilj je pred vsako slicico pobarvan z znano barvo, zato bi
//    vsak clear ali izris izven viewporta (ali mimo blenda) spremenil hash. Po
//    vsakem klicu ProcessOpenGL bench preveri, da je stanje gostitelja
//    (barva za clear, viewport, blend, scissor, mask, vezave) ostalo enako.
//
// Uporaba (prek bench.sh):
//   bench_slices [--slices N] [--blocks N | --frames N] [--gpuquery] [--dump DIR | --hash]
//                [--float] [--edge] [--edgepoint] [--hideall] [--scenarios N] [--host M,...]
//                [WxH ...]
// --frames N je stari nacin podajanja dolzine meritve: N slicic = ceil(N/12)
// blokov (diff_vs.sh poda --frames 10, kar je en blok; tam se cas ne bere).
//   bench_slices --compare DIR_A DIR_B
#include PLUGIN_HEADER

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <mach/mach.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <string>
#include <vector>

// ---- Lazna ura ------------------------------------------------------------
// Definicija v izvrsljivi datoteki ima pri povezovanju prednost pred tisto v
// libc++.dylib, zato vsa koda vticnika (in SDK) vidi to uro. Bench sam meri
// cas s clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW), nikoli s steady_clock.
namespace
{
long long g_fakeNs = 1000000000LL;// zacne pri 1 s, da min() nikoli ne velja za "zdaj"
}
namespace std
{
inline namespace __1
{
namespace chrono
{
steady_clock::time_point steady_clock::now() noexcept
{
	return time_point( duration( g_fakeNs ) );
}
}// namespace chrono

// Random in RandomBlend sejeta mt19937 z random_device: tudi ta je tu
// stalen, sicer dva zagona nikoli ne bi izbrala istih rezin.
unsigned int random_device::operator()()
{
	return 0x5eed1234u;
}
}// namespace __1
}// namespace std

namespace
{
const long long kFrameNs = 1000000000LL / 60;
const int       kBlockFrames = 12;// slicic v enem merjenem bloku (glFinish le na koncu)

double NowMs()
{
	return static_cast< double >( clock_gettime_nsec_np( CLOCK_MONOTONIC_RAW ) ) / 1e6;
}

double Median( std::vector< double > v )
{
	std::sort( v.begin(), v.end() );
	return v.empty() ? 0.0 : v[ v.size() / 2 ];
}

// Percentil p (0..1) po najblizjem rangu; za razpon med bloki.
double Percentile( std::vector< double > v, double p )
{
	if( v.empty() )
		return 0.0;
	std::sort( v.begin(), v.end() );
	const size_t i = static_cast< size_t >( std::lround( p * static_cast< double >( v.size() - 1 ) ) );
	return v[ std::min( i, v.size() - 1 ) ];
}

double FootprintMB()
{
	task_vm_info_data_t    info{};
	mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
	if( task_info( mach_task_self(), TASK_VM_INFO, reinterpret_cast< task_info_t >( &info ), &count ) != KERN_SUCCESS )
		return 0.0;
	return static_cast< double >( info.phys_footprint ) / ( 1024.0 * 1024.0 );
}

// Preprost ponovljiv generator (xorshift32): enak v obeh gradnjah.
struct Rng
{
	std::uint32_t s;
	explicit Rng( std::uint32_t seed ) :
		s( seed ? seed : 1u )
	{
	}
	std::uint32_t Next()
	{
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		return s;
	}
	float Unit()
	{
		return static_cast< float >( Next() >> 8 ) / 16777216.0f;
	}
};

int failures = 0;
bool verbose = false;

void Fail( const std::string& what )
{
	std::printf( "FAIL: %s\n", what.c_str() );
	++failures;
}

void LogCallback( char* msg )
{
	if( verbose )
		std::printf( "  [log] %s\n", msg );
}

// ---- Sinteticna stena -----------------------------------------------------
struct Quad
{
	std::string name;
	float       x[ 4 ], y[ 4 ];
};

void AddRect( std::vector< Quad >& out, const std::string& name, float x0, float y0, float x1, float y1 )
{
	Quad q;
	q.name = name;
	q.x[ 0 ] = x0, q.y[ 0 ] = y0;
	q.x[ 1 ] = x1, q.y[ 1 ] = y0;
	q.x[ 2 ] = x1, q.y[ 2 ] = y1;
	q.x[ 3 ] = x0, q.y[ 3 ] = y1;
	out.push_back( q );
}

void AddRotated( std::vector< Quad >& out, const std::string& name, float cx, float cy, float w, float h, float angle )
{
	Quad        q;
	const float c = std::cos( angle ), s = std::sin( angle );
	const float lx[ 4 ] = { -w / 2, w / 2, w / 2, -w / 2 };
	const float ly[ 4 ] = { -h / 2, -h / 2, h / 2, h / 2 };
	q.name = name;
	for( int k = 0; k < 4; ++k )
	{
		// Zaokrozeno na 1/1000 px, kot bi bilo v XML.
		q.x[ k ] = std::round( ( cx + lx[ k ] * c - ly[ k ] * s ) * 1000.0f ) / 1000.0f;
		q.y[ k ] = std::round( ( cy + lx[ k ] * s + ly[ k ] * c ) * 1000.0f ) / 1000.0f;
	}
	out.push_back( q );
}

// Okoli `target` rezin: mreza cols x rows z 8 % razmika, zgornja vrstica
// delno odstranjena (asimetrija), trije gnezdeni kvadrati in nekaj zasukanih
// rezin, ki delno prekrivajo mrezo. `edge` doda se robne primere (kolinearna,
// zelo ozka, zelo ostra, nekonveksna, izven platna, izrojena v tocko) -- te
// le za primerjavo izhoda, ne za merjenje casa.
std::vector< Quad > MakeWall( int W, int H, int target, bool edge )
{
	std::vector< Quad > q;
	const int           nRot = 6, nNest = 3;
	int                 cells = std::max( 1, target - nRot - nNest + 4 );// +4: odstranjene v zgornji vrstici
	int                 cols  = std::max( 1, static_cast< int >( std::round( std::sqrt( cells * 16.0 / 9.0 ) ) ) );
	int                 rows  = std::max( 1, ( cells + cols - 1 ) / cols );
	const float         cw = static_cast< float >( W ) / cols, ch = static_cast< float >( H ) / rows;
	int                 idx = 0;
	for( int r = 0; r < rows; ++r )
		for( int c = 0; c < cols; ++c )
		{
			if( r == 0 && c < 4 )
				continue;
			if( static_cast< int >( q.size() ) >= target - nRot - nNest )
				break;
			const float gx = cw * 0.04f, gy = ch * 0.04f;
			AddRect( q, "S" + std::to_string( idx++ ), std::round( c * cw + gx ), std::round( r * ch + gy ),
			         std::round( ( c + 1 ) * cw - gx ), std::round( ( r + 1 ) * ch - gy ) );
		}
	// Gnezdeni kvadrati (koncentricni) v levem spodnjem delu.
	const float nx = W * 0.22f, ny = H * 0.70f, ns = std::min( W, H ) * 0.18f;
	for( int k = 0; k < nNest; ++k )
	{
		const float h = ns * ( 1.0f - 0.3f * k ) / 2;
		AddRect( q, "Ring " + std::to_string( k + 1 ), std::round( nx - h ), std::round( ny - h ), std::round( nx + h ), std::round( ny + h ) );
	}
	const float angles[ nRot ] = { 0.2618f, 0.5236f, 0.7854f, 1.5707963f, -0.72f, 2.4f };
	for( int k = 0; k < nRot; ++k )
		AddRotated( q, "Rot " + std::to_string( k ), W * ( 0.12f + 0.15f * k ), H * ( 0.30f + 0.08f * ( k % 3 ) ),
		            cw * 1.6f, ch * 0.9f, angles[ k ] );
	if( edge )
	{
		Quad a;
		a.name = "Edge collinear";
		for( int k = 0; k < 4; ++k )
			a.x[ k ] = W * 0.3f + 40.0f * k, a.y[ k ] = H * 0.5f + 20.0f * k;
		q.push_back( a );
		AddRect( q, "Edge thin", W * 0.6f, H * 0.1f, W * 0.6f + 0.3f, H * 0.9f );
		Quad b;// zelo oster paralelogram
		b.name = "Edge sharp";
		b.x[ 0 ] = W * 0.1f, b.y[ 0 ] = H * 0.2f;
		b.x[ 1 ] = W * 0.9f, b.y[ 1 ] = H * 0.2f + 6.0f;
		b.x[ 2 ] = W * 0.9f, b.y[ 2 ] = H * 0.2f + 9.0f;
		b.x[ 3 ] = W * 0.1f, b.y[ 3 ] = H * 0.2f + 3.0f;
		q.push_back( b );
		Quad c;// nekonveksen (pusica)
		c.name = "Edge concave";
		c.x[ 0 ] = W * 0.5f, c.y[ 0 ] = H * 0.6f;
		c.x[ 1 ] = W * 0.6f, c.y[ 1 ] = H * 0.8f;
		c.x[ 2 ] = W * 0.5f, c.y[ 2 ] = H * 0.7f;
		c.x[ 3 ] = W * 0.4f, c.y[ 3 ] = H * 0.8f;
		q.push_back( c );
		Quad d;// samoprekrizan (metuljcek)
		d.name = "Edge bowtie";
		d.x[ 0 ] = W * 0.7f, d.y[ 0 ] = H * 0.6f;
		d.x[ 1 ] = W * 0.8f, d.y[ 1 ] = H * 0.7f;
		d.x[ 2 ] = W * 0.8f, d.y[ 2 ] = H * 0.6f;
		d.x[ 3 ] = W * 0.7f, d.y[ 3 ] = H * 0.7f;
		q.push_back( d );
		AddRect( q, "Edge offcanvas", -500.0f, -400.0f, -100.0f, -50.0f );
		AddRect( q, "Edge straddle", W - 60.0f, H - 50.0f, W + 300.0f, H + 200.0f );
		AddRect( q, "Edge tiny", W * 0.45f, H * 0.35f, W * 0.45f + 1.0f, H * 0.35f + 1.0f );
		AddRect( q, "Edge halfpx", W * 0.47f + 0.5f, H * 0.37f + 0.5f, W * 0.47f + 30.5f, H * 0.37f + 20.5f );
	}
	return q;
}

void WriteWall( const std::string& home, int W, int H, const std::vector< Quad >& wall, bool pointDegenerate, bool hideAll )
{
	const std::string prefs = home + "/Documents/Resolume Arena/Preferences";
	std::string       cmd   = "mkdir -p \"" + prefs + "\" \"" + home + "/Documents/Resolume Arena/Presets/Advanced Output\"";
	if( std::system( cmd.c_str() ) != 0 )
		Fail( "mkdir " + prefs );
	std::ofstream x( prefs + "/AdvancedOutput.xml" );
	x << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<ScreenSetup name=\"ScreenSetup\">\n";
	x << "<CurrentCompositionTextureSize width=\"" << W << "\" height=\"" << H << "\"/>\n<screens>\n";
	x << "<Screen name=\"Bench\"><layers>\n";
	char buf[ 256 ];
	for( const Quad& q : wall )
	{
		x << "<Slice><Params><Param name=\"Name\" value=\"" << q.name << "\"/></Params><InputRect>";
		for( int k = 0; k < 4; ++k )
		{
			std::snprintf( buf, sizeof( buf ), "<v x=\"%.4f\" y=\"%.4f\"/>", q.x[ k ], q.y[ k ] );
			x << buf;
		}
		x << "</InputRect></Slice>\n";
	}
	if( pointDegenerate )
	{
		// Izrojena v tocko: stara koda jo zadene POVSOD (vsi vektorski
		// produkti so 0). Samo za --edge primerjavo.
		x << "<Slice><Params><Param name=\"Name\" value=\"Edge point\"/></Params><InputRect>";
		for( int k = 0; k < 4; ++k )
			x << "<v x=\"" << W / 3 << "\" y=\"" << H / 3 << "\"/>";
		x << "</InputRect></Slice>\n";
	}
	x << "</layers></Screen>\n</screens>\n</ScreenSetup>\n";
	x.close();

	// Zaporedje: 24 korakov, korak k = rezine z indeksom % 24 == k; dve skriti.
	std::ofstream j( prefs + "/ChaserSequences.json" );
	j << "{\n  \"sequences\": [\n    { \"name\": \"Bench\", \"steps\": [\n";
	const int steps = 24;
	for( int k = 0; k < steps; ++k )
	{
		j << "      [";
		bool first = true;
		for( size_t i = static_cast< size_t >( k ); i < wall.size(); i += steps )
		{
			j << ( first ? "" : ", " ) << "\"" << wall[ i ].name << "\"";
			first = false;
		}
		j << "]" << ( k + 1 < steps ? "," : "" ) << "\n";
	}
	j << "    ] },\n    { \"name\": \"Odd\", \"steps\": [[";
	for( size_t i = 0; i < wall.size(); i += 2 )
		j << ( i ? ", " : "" ) << "\"" << wall[ i ].name << "\"";
	j << "]] }\n  ],\n  \"hiddenSlices\": [";
	if( hideAll )
	{
		// Vse skrite: vticnik nalozi en stolpec, ki ga noben piksel ne zadene.
		for( size_t i = 0; i < wall.size(); ++i )
			j << ( i ? ", " : "" ) << "\"" << wall[ i ].name << "\"";
	}
	else
		j << "\"S5\", \"S77\"";
	j << "],\n";
	j << "  \"views\": [ { \"name\": \"Half\", \"slices\": [";
	for( size_t i = 0; i < wall.size(); i += 2 )
		j << ( i ? ", " : "" ) << "\"" << wall[ i ].name << "\"";
	j << "] } ]\n}\n";
}

// ---- GL okolje ------------------------------------------------------------
struct Target
{
	GLuint tex = 0, fbo = 0;
};

Target MakeTarget( int w, int h, bool asFloat )
{
	Target t;
	glGenTextures( 1, &t.tex );
	glBindTexture( GL_TEXTURE_2D, t.tex );
	glTexImage2D( GL_TEXTURE_2D, 0, asFloat ? GL_RGBA32F : GL_RGBA8, w, h, 0, GL_RGBA, asFloat ? GL_FLOAT : GL_UNSIGNED_BYTE, nullptr );
	glBindTexture( GL_TEXTURE_2D, 0 );
	glGenFramebuffers( 1, &t.fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, t.fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0 );
	if( glCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE )
		Fail( "FBO incomplete" );
	return t;
}

void FreeTarget( Target& t )
{
	glDeleteFramebuffers( 1, &t.fbo );
	glDeleteTextures( 1, &t.tex );
	t = Target{};
}

// Razgiban vhod (premultiplied, alfa 255): diagonalni pasovi, krog, sum.
GLuint MakeInput( int w, int h, int variant )
{
	std::vector< std::uint8_t > px( static_cast< size_t >( w ) * h * 4 );
	Rng                          rng( 1234u + variant );
	for( int y = 0; y < h; ++y )
		for( int x = 0; x < w; ++x )
		{
			const float fx = static_cast< float >( x ) / w, fy = static_cast< float >( y ) / h;
			float       v  = 0.5f + 0.5f * std::sin( ( fx * ( 7.0f + variant ) + fy * 3.0f ) * 3.14159f );
			const float dx = fx - 0.35f, dy = fy - 0.5f;
			if( dx * dx * 3.0f + dy * dy < 0.08f )
				v = variant ? 0.2f : 1.0f;
			std::uint8_t* p = &px[ ( static_cast< size_t >( y ) * w + x ) * 4 ];
			p[ 0 ] = static_cast< std::uint8_t >( v * 255.0f );
			p[ 1 ] = static_cast< std::uint8_t >( ( 1.0f - fy ) * 255.0f );
			p[ 2 ] = static_cast< std::uint8_t >( rng.Next() & 0xff );
			p[ 3 ] = 255;
		}
	GLuint tex = 0;
	glGenTextures( 1, &tex );
	glBindTexture( GL_TEXTURE_2D, tex );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data() );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return tex;
}

int FindParam( PLUGIN_CLASS& p, const char* name )
{
	for( unsigned int i = 0; i < p.GetNumParams(); ++i )
		if( std::strcmp( p.GetParamName( i ), name ) == 0 )
			return static_cast< int >( i );
	return -1;
}

// Psevdonakljucni parametri za scenarij s (s = 0: privzeti). Dogodki,
// besedilo in datoteke ostanejo nedotaknjeni.
void ApplyScenario( PLUGIN_CLASS& p, int s )
{
	if( s == 0 )
		return;
	Rng rng( 0x9e3779b9u * static_cast< std::uint32_t >( s ) );
	for( unsigned int i = 0; i < p.GetNumParams(); ++i )
	{
		const unsigned int type = p.GetParamType( i );
		const float        r    = rng.Unit();
		if( type == FF_TYPE_EVENT || type == FF_TYPE_TEXT || type == FF_TYPE_FILE || type == FF_TYPE_BUFFER )
			continue;
		if( r < 0.35f )
			continue;// priblizno tretjina ostane privzeta
		const float r2 = rng.Unit();
		if( type == FF_TYPE_BOOLEAN )
			p.SetFloatParameter( i, r2 < 0.5f ? 0.0f : 1.0f );
		else if( type == FF_TYPE_OPTION )
		{
			const unsigned int n = p.GetNumParamElements( i );
			if( n > 0 )
			{
				FFMixed v = p.GetParamElementDefault( i, std::min( n - 1, static_cast< unsigned int >( r2 * n ) ) );
				float   f;
				std::memcpy( &f, &v.UIntValue, sizeof( f ) );
				p.SetFloatParameter( i, f );
			}
		}
		else
		{
			const RangeStruct range = p.GetParamRange( i );
			p.SetFloatParameter( i, range.min + ( range.max - range.min ) * r2 );
		}
	}
}

// Stanje GL gostitelja med klicem ProcessOpenGL. None = privzeto (blend in
// scissor izklopljena, viewport cel cilj). Pri Blend, Viewport in
// ViewportCorner bi clear celega cilja pred izrisom spremenil izhod (preverjeno
// s prisilnim clearom); Scissor in Mask glClear uposteva enako kot izris.
enum class HostMode
{
	None,
	Prefill,       // le znana barva v cilju pred vsako slicico
	Blend,         // blend ON, premultiplied "over": izhod bere cilj
	Viewport,      // viewport 3/4 cilja, zamaknjen za 1/8
	ViewportCorner,// viewport 3/4 cilja od (0,0): razlikuje le velikost
	Scissor,       // scissor 3/4 cilja
	ScissorFull,   // scissor vklopljen, a pokrije cel cilj
	Mask           // color mask brez alfe
};

const char* HostModeName( HostMode m )
{
	switch( m )
	{
	case HostMode::None: return "";
	case HostMode::Prefill: return "_hprefill";
	case HostMode::Blend: return "_hblend";
	case HostMode::Viewport: return "_hviewport";
	case HostMode::ViewportCorner: return "_hviewportcorner";
	case HostMode::Scissor: return "_hscissor";
	case HostMode::ScissorFull: return "_hscissorfull";
	case HostMode::Mask: return "_hmask";
	}
	return "";
}

bool ParseHostMode( const std::string& name, HostMode* out )
{
	for( HostMode m : { HostMode::Prefill, HostMode::Blend, HostMode::Viewport, HostMode::ViewportCorner, HostMode::Scissor,
	                    HostMode::ScissorFull, HostMode::Mask } )
		if( name == HostModeName( m ) + 2 )
		{
			*out = m;
			return true;
		}
	return false;
}

// Barva, s katero bench pred vsako slicico (v nacinih --host) pobarva cilj,
// in gostiteljeva barva za clear, ki jo mora vticnik pustiti nespremenjeno.
const float kPrefill[ 4 ]    = { 0.25f, 0.5f, 0.75f, 1.0f };
const float kHostClear[ 4 ] = { 0.125f, 0.375f, 0.625f, 0.5f };

struct Frame
{
	PLUGIN_CLASS&    plugin;
	int              stepParam;
	bool             pressEvents = false;
	int              frame       = 0;
	FFGLTextureStruct in[ 2 ];
	FFGLTextureStruct* list[ 2 ];
	int              W = 0, H = 0;
	HostMode         host = HostMode::None;

	// Privzeto stanje (kot ga pusti bench), pred in po vsaki slicici.
	void DefaultState()
	{
		glDisable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );
		glDisable( GL_SCISSOR_TEST );
		glScissor( 0, 0, W, H );
		glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
		glViewport( 0, 0, W, H );
		glClearColor( kHostClear[ 0 ], kHostClear[ 1 ], kHostClear[ 2 ], kHostClear[ 3 ] );
	}

	void ApplyHost( GLuint fbo )
	{
		if( host == HostMode::None )
			return;
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		glClearColor( kPrefill[ 0 ], kPrefill[ 1 ], kPrefill[ 2 ], kPrefill[ 3 ] );
		glClear( GL_COLOR_BUFFER_BIT );
		glClearColor( kHostClear[ 0 ], kHostClear[ 1 ], kHostClear[ 2 ], kHostClear[ 3 ] );
		switch( host )
		{
		case HostMode::Blend:
			glEnable( GL_BLEND );
			glBlendFunc( GL_ONE, GL_ONE_MINUS_SRC_ALPHA );
			break;
		case HostMode::Viewport: glViewport( W / 8, H / 8, W * 3 / 4, H * 3 / 4 ); break;
		case HostMode::ViewportCorner: glViewport( 0, 0, W * 3 / 4, H * 3 / 4 ); break;
		case HostMode::Scissor:
			glEnable( GL_SCISSOR_TEST );
			glScissor( W / 8, H / 8, W * 3 / 4, H * 3 / 4 );
			break;
		case HostMode::ScissorFull:
			glEnable( GL_SCISSOR_TEST );
			glScissor( 0, 0, W, H );
			break;
		case HostMode::Mask: glColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE ); break;
		default: break;
		}
	}

	// Po ProcessOpenGL mora biti stanje gostitelja tako, kot ga je nastavil.
	void CheckHost()
	{
		GLfloat cc[ 4 ];
		glGetFloatv( GL_COLOR_CLEAR_VALUE, cc );
		GLint vp[ 4 ], sc[ 4 ], tex = -1, unit = -1, rb = -1;
		glGetIntegerv( GL_VIEWPORT, vp );
		glGetIntegerv( GL_SCISSOR_BOX, sc );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &unit );
		glGetIntegerv( GL_TEXTURE_BINDING_2D, &tex );
		glGetIntegerv( GL_RENDERBUFFER_BINDING, &rb );
		GLboolean mask[ 4 ];
		glGetBooleanv( GL_COLOR_WRITEMASK, mask );
		const bool blendWant   = host == HostMode::Blend;
		const bool scissorWant = host == HostMode::Scissor || host == HostMode::ScissorFull;
		const bool maskWant    = host != HostMode::Mask;
		bool       vpOk        = vp[ 0 ] == 0 && vp[ 1 ] == 0 && vp[ 2 ] == W && vp[ 3 ] == H;
		if( host == HostMode::Viewport )
			vpOk = vp[ 0 ] == W / 8 && vp[ 1 ] == H / 8 && vp[ 2 ] == W * 3 / 4 && vp[ 3 ] == H * 3 / 4;
		else if( host == HostMode::ViewportCorner )
			vpOk = vp[ 0 ] == 0 && vp[ 1 ] == 0 && vp[ 2 ] == W * 3 / 4 && vp[ 3 ] == H * 3 / 4;
		if( std::memcmp( cc, kHostClear, sizeof( cc ) ) != 0 || !vpOk || ( glIsEnabled( GL_BLEND ) != 0 ) != blendWant ||
		    ( glIsEnabled( GL_SCISSOR_TEST ) != 0 ) != scissorWant || ( mask[ 3 ] != 0 ) != maskWant || !mask[ 0 ] ||
		    unit != GL_TEXTURE0 || tex != 0 || rb != 0 )
		{
			if( !hostStateFailed )
				Fail( std::string( "host GL state changed by ProcessOpenGL" ) + HostModeName( host ) );
			hostStateFailed = true;
		}
	}
	bool hostStateFailed = false;
	double lastCpuMs     = 0.0;// CPU cas zadnjega klica ProcessOpenGL (brez priprave stanja)

	FFResult Run( GLuint fbo )
	{
		g_fakeNs += kFrameNs;
		const double t = static_cast< double >( g_fakeNs ) / 1e9;
		plugin.SetTime( t );
		plugin.SetBeatInfo( 120.0f, static_cast< float >( std::fmod( t * 0.5, 1.0 ) ) );
		if( stepParam >= 0 )
			plugin.SetFloatParameter( static_cast< unsigned int >( stepParam ), static_cast< float >( ( frame % 240 ) / 240.0 ) );
		// V scenarijih (ne pri merjenju casa) se vsak dogodek (Next, Blast,
		// ...) pritisne na slicicah 3 in 7 in spusti na naslednji, da Bumper,
		// Random in Wiper (Manual) sploh kaj prizgejo.
		if( pressEvents && ( frame == 3 || frame == 4 || frame == 7 || frame == 8 ) )
			for( unsigned int i = 0; i < plugin.GetNumParams(); ++i )
				if( plugin.GetParamType( i ) == FF_TYPE_EVENT )
					plugin.SetFloatParameter( i, ( frame == 3 || frame == 7 ) ? 1.0f : 0.0f );
		++frame;
		ProcessOpenGLStruct gl = { 2, list, fbo };
		DefaultState();
		ApplyHost( fbo );
		glBindFramebuffer( GL_FRAMEBUFFER, fbo );
		const double   a = NowMs();
		const FFResult r = plugin.ProcessOpenGL( &gl );
		lastCpuMs        = NowMs() - a;
		CheckHost();
		DefaultState();
		return r;
	}
};

// Prebere izhod; vrne delez osvetljenih pikslov in FNV-1a 64 bajtov. Prazna
// pot: nic na disk (--hash), sicer surova slika (--dump; 4K float je 133 MB).
bool Dump( const std::string& path, int w, int h, bool asFloat, GLuint fbo, double* litFraction, std::uint64_t* hash )
{
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	const size_t n = static_cast< size_t >( w ) * h * 4;
	std::vector< std::uint8_t > bytes( n * ( asFloat ? 4 : 1 ) );
	glReadPixels( 0, 0, w, h, GL_RGBA, asFloat ? GL_FLOAT : GL_UNSIGNED_BYTE, bytes.data() );
	size_t lit = 0;
	for( size_t i = 0; i < n; i += 4 )
	{
		float m;
		if( asFloat )
		{
			float f[ 3 ];
			std::memcpy( f, &bytes[ i * 4 ], sizeof( f ) );
			m = std::max( f[ 0 ], std::max( f[ 1 ], f[ 2 ] ) );
		}
		else
			m = std::max( bytes[ i ], std::max( bytes[ i + 1 ], bytes[ i + 2 ] ) ) / 255.0f;
		if( m > 0.05f )
			++lit;
	}
	*litFraction = static_cast< double >( lit ) / ( n / 4 );
	std::uint64_t hv = 1469598103934665603ULL;
	for( std::uint8_t b : bytes )
		hv = ( hv ^ b ) * 1099511628211ULL;
	*hash = hv;
	if( path.empty() )
		return true;
	FILE* f = std::fopen( path.c_str(), "wb" );
	if( !f )
		return false;
	std::fwrite( bytes.data(), 1, bytes.size(), f );
	std::fclose( f );
	return true;
}

struct Options
{
	int         slices    = 200;
	int         blocks    = 40;// merjeni bloki po kBlockFrames slicic
	bool        gpuQuery  = false;
	int         scenarios = 8;
	bool        asFloat   = false;
	int         edge      = 0;// 1 = robni primeri, 2 = se rezina, skrcena v tocko, 3 = vse skrite
	std::string dumpDir;
	bool        hashOnly = false;
	std::string scratch;
	std::vector< HostMode > hosts{ HostMode::None };
};

void Bench( int W, int H, const Options& o )
{
	// Vsaka locljivost ima svoj lazni HOME, da plugin vidi tocno to steno.
	const std::string home = o.scratch + "/home_" + std::to_string( W ) + "x" + std::to_string( H ) + ( o.edge == 3 ? "_hidden" : o.edge == 2 ? "_edgept" : o.edge ? "_edge" : "" );
	const std::vector< Quad > wall = MakeWall( W, H, o.slices, o.edge != 0 );
	WriteWall( home, W, H, wall, o.edge == 2, o.edge == 3 );
	setenv( "HOME", home.c_str(), 1 );

	const GLuint inA = MakeInput( W, H, 0 ), inB = MakeInput( W, H, 1 );
	Target       t0 = MakeTarget( W, H, o.asFloat ), t1 = MakeTarget( W, H, o.asFloat );
	glViewport( 0, 0, W, H );
	// Cilja enkrat pobrisi, da driver zares dodeli njun pomnilnik, preden se
	// izmeri izhodisce (sicer bi ga phys_footprint pripisal vticniku).
	for( GLuint f : { t0.fbo, t1.fbo } )
	{
		glBindFramebuffer( GL_FRAMEBUFFER, f );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		glClear( GL_COLOR_BUFFER_BIT );
	}
	glFinish();

	const int nScen = ( o.dumpDir.empty() && !o.hashOnly ) ? 1 : 1 + o.scenarios;
	for( HostMode host : o.hosts )
	for( int s = 0; s < nScen; ++s )
	{
		g_fakeNs                  = 1000000000LL;// vsak scenarij od iste tocke
		const double memBefore    = FootprintMB();
		auto*        pluginHolder = new PLUGIN_CLASS();
		PLUGIN_CLASS& plugin      = *pluginHolder;
		FFGLViewportStruct vp     = { 0, 0, static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ) };
		if( plugin.InitGL( &vp ) != FF_SUCCESS )
		{
			Fail( "InitGL " + std::to_string( W ) + "x" + std::to_string( H ) );
			delete pluginHolder;
			continue;
		}
		ApplyScenario( plugin, s );
		Frame fr{ plugin, FindParam( plugin, "Step" ) };
		fr.pressEvents = s > 0;
		fr.W           = W;
		fr.H           = H;
		fr.host        = host;
		for( int k = 0; k < 2; ++k )
		{
			fr.in[ k ]   = { static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ), static_cast< FFUInt32 >( W ), static_cast< FFUInt32 >( H ), k ? inB : inA };
			fr.list[ k ] = &fr.in[ k ];
		}

		// Ogrevanje (tudi prvi reparse in prevajanje).
		bool ok = true;
		for( int i = 0; i < 12; ++i )
			ok = fr.Run( ( i & 1 ) ? t1.fbo : t0.fbo ) == FF_SUCCESS && ok;
		glFinish();

		if( !o.dumpDir.empty() || o.hashOnly )
		{
			double            lit  = 0.0;
			std::uint64_t     hash = 0;
			const std::string name = std::to_string( W ) + "x" + std::to_string( H ) + ( o.edge == 3 ? "_hidden" : o.edge == 2 ? "_edgept" : o.edge ? "_edge" : "" ) + HostModeName( host ) + "_s" + std::to_string( s ) + ( o.asFloat ? ".f32" : ".rgba" );
			const std::string path = o.hashOnly ? std::string() : o.dumpDir + "/" + name;
			// Zadnja slicica ogrevanja je sla v t1 (i = 11).
			if( !Dump( path, W, H, o.asFloat, t1.fbo, &lit, &hash ) )
				Fail( "dump " + path );
			std::printf( "HASH %-28s %016llx\tlit %.3f\n", name.c_str(), static_cast< unsigned long long >( hash ), lit );
		}

		if( s == 0 )
		{
			// Stenski cas: bloki po kBlockFrames slicic brez vmesnega cakanja,
			// tako kot gostitelj poganja slicice; glFinish pred blokom (prazen
			// GPU) in po njem. Ena slicica = cas bloka / kBlockFrames.
			std::vector< double > blockMs, cpu;
			int                   frameNo = 0;
			for( int b = 0; b < o.blocks; ++b )
			{
				glFinish();
				const double t0w = NowMs();
				for( int i = 0; i < kBlockFrames; ++i, ++frameNo )
				{
					ok = fr.Run( ( frameNo & 1 ) ? t1.fbo : t0.fbo ) == FF_SUCCESS && ok;
					cpu.push_back( fr.lastCpuMs );
				}
				glFinish();
				blockMs.push_back( ( NowMs() - t0w ) / kBlockFrames );
			}
			const double memAfter = FootprintMB();
			std::printf( "%dx%d%s\t%zu slices\twall %7.3f ms/frame (p10 %.3f, p90 %.3f, %d blocks x %d)\tCPU %7.3f ms\tfootprint +%.1f MB (proc %.1f MB)\n",
			             W, H, HostModeName( host ), wall.size(), Median( blockMs ), Percentile( blockMs, 0.1 ), Percentile( blockMs, 0.9 ),
			             o.blocks, kBlockFrames, Median( cpu ), memAfter - memBefore, memAfter );

			if( o.gpuQuery )
			{
				// Neobvezno, NEZANESLJIVO na Apple GL nad Metalom: poizvedba
				// GL_TIME_ELAPSED okoli ene slicice na praznem GPU. Le za
				// primerjavo s starimi stevilkami; zgornja vrstica je meritev.
				const int             n = o.blocks * kBlockFrames;
				std::vector< GLuint > q( static_cast< size_t >( n ) );
				glGenQueries( n, q.data() );
				for( int i = 0; i < n; ++i, ++frameNo )
				{
					glFinish();
					glBeginQuery( GL_TIME_ELAPSED, q[ static_cast< size_t >( i ) ] );
					ok = fr.Run( ( frameNo & 1 ) ? t1.fbo : t0.fbo ) == FF_SUCCESS && ok;
					glEndQuery( GL_TIME_ELAPSED );
				}
				glFinish();
				std::vector< double > gpu;
				for( int i = 0; i < n; ++i )
				{
					GLuint64 ns = 0;
					glGetQueryObjectui64v( q[ static_cast< size_t >( i ) ], GL_QUERY_RESULT, &ns );
					gpu.push_back( static_cast< double >( ns ) / 1e6 );
				}
				glDeleteQueries( n, q.data() );
				std::printf( "%dx%d%s\tGPU query (isolated frame, unreliable on Apple GL) %7.3f ms\n", W, H, HostModeName( host ), Median( gpu ) );
			}
		}
		if( !ok )
			Fail( "ProcessOpenGL " + std::to_string( W ) + "x" + std::to_string( H ) + " scenario " + std::to_string( s ) );
		plugin.DeInitGL();
		delete pluginHolder;
	}

	FreeTarget( t0 );
	FreeTarget( t1 );
	glDeleteTextures( 1, &inA );
	glDeleteTextures( 1, &inB );
}

// Primerja vse istoimenske datoteke v dveh mapah (bajt za bajtom za .rgba,
// kot float za .f32). Izpise najvecjo absolutno razliko in stevilo razlicnih
// komponent; nenicelna koda, ce se kaj razlikuje vec kot `tol`.
int Compare( const std::string& a, const std::string& b, double tol )
{
	DIR* d = opendir( a.c_str() );
	if( !d )
		return 2;
	std::vector< std::string > names;
	while( dirent* e = readdir( d ) )
		if( e->d_name[ 0 ] != '.' )
			names.push_back( e->d_name );
	closedir( d );
	std::sort( names.begin(), names.end() );
	int bad = 0;
	for( const std::string& n : names )
	{
		std::ifstream fa( a + "/" + n, std::ios::binary ), fb( b + "/" + n, std::ios::binary );
		std::vector< char > da( ( std::istreambuf_iterator< char >( fa ) ), std::istreambuf_iterator< char >() );
		std::vector< char > db( ( std::istreambuf_iterator< char >( fb ) ), std::istreambuf_iterator< char >() );
		if( da.size() != db.size() || da.empty() )
		{
			std::printf( "%-28s size mismatch (%zu vs %zu)\n", n.c_str(), da.size(), db.size() );
			++bad;
			continue;
		}
		const bool isFloat = n.size() > 4 && n.compare( n.size() - 4, 4, ".f32" ) == 0;
		double     maxDiff = 0.0;
		size_t     nDiff   = 0;
		if( isFloat )
		{
			const size_t cnt = da.size() / 4;
			for( size_t i = 0; i < cnt; ++i )
			{
				float x, y;
				std::memcpy( &x, &da[ i * 4 ], 4 );
				std::memcpy( &y, &db[ i * 4 ], 4 );
				if( std::memcmp( &x, &y, 4 ) != 0 )
				{
					++nDiff;
					maxDiff = std::max( maxDiff, static_cast< double >( std::fabs( x - y ) ) );
				}
			}
		}
		else
		{
			for( size_t i = 0; i < da.size(); ++i )
			{
				const int dd = std::abs( static_cast< int >( static_cast< unsigned char >( da[ i ] ) ) - static_cast< unsigned char >( db[ i ] ) );
				if( dd )
				{
					++nDiff;
					maxDiff = std::max( maxDiff, static_cast< double >( dd ) );
				}
			}
		}
		std::printf( "%-28s max abs diff %g%s, %zu differing components\n", n.c_str(), maxDiff, isFloat ? "" : " LSB", nDiff );
		if( maxDiff > tol )
			++bad;
	}
	std::printf( "%zu files compared, %d over tolerance %g\n", names.size(), bad, tol );
	return bad ? 1 : 0;
}
}// namespace

int main( int argc, char** argv )
{
	Options                  o;
	std::vector< std::pair< int, int > > sizes;
	for( int i = 1; i < argc; ++i )
	{
		const std::string a = argv[ i ];
		if( a == "--compare" && i + 2 < argc )
		{
			const double tol = ( i + 3 < argc ) ? std::atof( argv[ i + 3 ] ) : 0.0;
			return Compare( argv[ i + 1 ], argv[ i + 2 ], tol );
		}
		if( a == "--slices" && i + 1 < argc )
			o.slices = std::atoi( argv[ ++i ] );
		else if( a == "--blocks" && i + 1 < argc )
			o.blocks = std::max( 1, std::atoi( argv[ ++i ] ) );
		else if( a == "--frames" && i + 1 < argc )
			o.blocks = std::max( 1, ( std::atoi( argv[ ++i ] ) + kBlockFrames - 1 ) / kBlockFrames );
		else if( a == "--gpuquery" )
			o.gpuQuery = true;
		else if( a == "--scenarios" && i + 1 < argc )
			o.scenarios = std::max( 0, std::atoi( argv[ ++i ] ) );
		else if( a == "--dump" && i + 1 < argc )
			o.dumpDir = argv[ ++i ];
		else if( a == "--hash" )
			o.hashOnly = true;
		else if( a == "--scratch" && i + 1 < argc )
			o.scratch = argv[ ++i ];
		else if( a == "--float" )
			o.asFloat = true;
		else if( a == "--edge" )
			o.edge = 1;
		else if( a == "--edgepoint" )
			o.edge = 2;
		else if( a == "--hideall" )
			o.edge = 3;
		else if( a == "--host" && i + 1 < argc )
		{
			// Seznam nacinov, loceni z vejico; "none" = privzeto stanje.
			o.hosts.clear();
			std::string list = argv[ ++i ];
			size_t      pos  = 0;
			while( pos <= list.size() )
			{
				const size_t      end  = std::min( list.find( ',', pos ), list.size() );
				const std::string item = list.substr( pos, end - pos );
				HostMode          m    = HostMode::None;
				if( item != "none" && !ParseHostMode( item, &m ) )
				{
					std::printf( "unknown --host mode '%s'\n", item.c_str() );
					return 2;
				}
				o.hosts.push_back( m );
				pos = end + 1;
			}
		}
		else if( a == "-v" )
			verbose = true;
		else
		{
			int w = 0, h = 0;
			if( std::sscanf( a.c_str(), "%dx%d", &w, &h ) == 2 && w > 0 && h > 0 )
				sizes.emplace_back( w, h );
		}
	}
	if( o.scratch.empty() )
	{
		std::printf( "--scratch DIR is required (fake HOME lives there)\n" );
		return 2;
	}
	if( sizes.empty() )
		sizes = { { 1920, 1080 }, { 3840, 2160 } };
	if( !o.dumpDir.empty() )
		mkdir( o.dumpDir.c_str(), 0755 );

	FFGLLog::SetLogCallback( &LogCallback );

	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, (CGLPixelFormatAttribute)kCGLOGLPVersion_GL4_Core,
		kCGLPFAAccelerated,
		(CGLPixelFormatAttribute)0
	};
	CGLPixelFormatObj pix;
	GLint             npix = 0;
	CGLContextObj     ctx  = nullptr;
	if( CGLChoosePixelFormat( attrs, &pix, &npix ) != kCGLNoError || CGLCreateContext( pix, nullptr, &ctx ) != kCGLNoError )
		return 1;
	CGLSetCurrentContext( ctx );

	for( const auto& s : sizes )
		Bench( s.first, s.second, o );

	CGLSetCurrentContext( nullptr );
	CGLDestroyContext( ctx );
	return failures ? 1 : 0;
}
