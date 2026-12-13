#pragma once
// SliceGrid: mreza kandidatov za iskanje rezine v fragment shaderju.
//
// Vsak shader rezin za vsak piksel isce PRVI stolpec SliceData, katerega
// cetverokotnik vsebuje piksel (first-match-wins). Prej je zanka sla cez VSE
// rezine, zato je cena rasla s stevilom pikslov krat stevilom rezin: 200
// rezin pri 4K je bilo 9 do 17 ms GPU na slicico (zdaj 0.8 do 1.4 ms,
// 7680x2160 s 400 rezinami 64 -> 1.5 ms). Ta razred enkrat (le ob
// spremembi geometrije ali velikosti platna) razdeli platno na celice
// velikosti potence 2 in za vsako celico shrani NARASCAJOC seznam
// stolpcev, ki piksel v tej celici sploh
// lahko zadenejo. Shader gre le cez ta seznam, z ISTIM testom na ISTIH
// podatkih in v istem vrstnem redu, zato je prvi zadetek isti kot prej in
// izhod bit za bitom enak (preverjeno s tools/bench_slices --compare).
//
// Zakaj seznam nikoli ne izpusti rezine, ki bi piksel zadela:
//  * Reject::BoundingBox (Outliner, Tiler, Sampler): shader rezino zavrne,
//    ce je piksel izven njenega bbox (vrstica "bounds"), zato zadostuje bbox,
//    razsirjen za 1 px (le varovalka, ce prevajalnik celico izracuna iz
//    malenkost drugace zaokrozenega pixelPos). Narobe obrnjen bbox
//    (min > max, rezina, ki je noben piksel ne zadene) ne gre v nobeno celico.
//  * Reject::QuadOnly (ostali): shader dela le PointInQuad. Za "lepo"
//    rezino (koncne koordinate |x| <= 16384, vse stranice >= 1 px, notranji
//    koti 10 do 170 stopinj, enotna smer ovijanja = konveksna) je dokazljivo,
//    da je test izven bbox, razsirjenega za 4 px, vedno false: za tocko na
//    razdalji D >= 4 px ima vsaj en rob izracunan vektorski produkt z
//    nasprotnim predznakom (|d| >= 4 px * sin(5 st.) * |rob| ~ 0.35 |rob|),
//    vsota tocnih produktov pa je 2 x ploscina, zato je vsaj en z istim
//    predznakom (|d| >= ploscina / 2); napaka float32 je reda 0.02 |rob|.
//    Vsaka druga rezina (izrojena v crto ali tocko, NaN, zelo ostra,
//    nekonveksna, metuljcek) gre v VSE celice, ker jo stari test lahko
//    zadene dalec izven bbox (rezina, skrcena v tocko, zadene povsod).
//  * Platno vecje od 16384 ali prevec vnosov: ena sama celica z vsemi
//    stolpci po vrsti, kar je natanko stara zanka.
//
// Uporaba v vticniku: InitGL() v InitGL, Update() z istimi stolpci, kot gredo
// v SliceData (tudi en sam stolpec "nihce ne zadene", ko so vse skrite, in 0,
// ko ni nic nalozeno), Bind() pred quad.Draw(), Unbind() po njem, DeInitGL()
// v DeInitGL. Update() ne naredi nicesar, ce se geometrija ni spremenila.
//
// Header-only in kopiran bajt za bajtom v vsak vticnik, ki bere rezine (isto
// pravilo neodvisnosti kot pri parserjih, glej korenski CLAUDE.md): nova
// datoteka v src/ ne potrebuje vnosa v nobenem seznamu virov.
//
// Shader stran (enak blok v vsakem .frag):
//   uniform isampler2D SliceGridCells; // RG32I (zacetek, stevilo) na celico
//   uniform isampler2D SliceGridList;  // R32I stolpci, 4096 na vrstico
//   uniform float SliceGridScale;      // 1 / velikost celice
//   uniform ivec2 SliceGridSize;       // stevilo celic

#include <FFGLSDK.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

class SliceGrid
{
public:
	enum class Reject
	{
		BoundingBox,// shader najprej zavrne piksle izven vrstice bounds
		QuadOnly    // shader dela le PointInQuad
	};

	// Enote tekstur: 0 do 11 so ze zasedene (Delayer: vhod, SliceData, Ring0
	// do Ring9), GL 4.1 jih zagotavlja 16.
	static constexpr int kCellsUnit = 14;
	static constexpr int kListUnit  = 15;
	// Sirina teksture seznama; shader: ivec2( j & 4095, j >> 12 ).
	static constexpr int kListWidth = 4096;

	SliceGrid()                              = default;
	SliceGrid( const SliceGrid& )            = delete;
	SliceGrid& operator=( const SliceGrid& ) = delete;

	void InitGL()
	{
		glGenTextures( 1, &cellsTexture );
		glGenTextures( 1, &listTexture );
		for( GLuint t : { cellsTexture, listTexture } )
		{
			glBindTexture( GL_TEXTURE_2D, t );
			// Celostevilske teksture morajo imeti NEAREST, sicer niso popolne
			// in texelFetch vrne 0.
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
			glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
		}
		glBindTexture( GL_TEXTURE_2D, 0 );
		valid = false;
		program = 0;
	}

	void DeInitGL()
	{
		if( cellsTexture != 0 )
			glDeleteTextures( 1, &cellsTexture );
		if( listTexture != 0 )
			glDeleteTextures( 1, &listTexture );
		cellsTexture = listTexture = 0;
		valid                      = false;
		program                    = 0;
	}

	// verts01 / verts23: vrstici 0 in 1 iz SliceData (4 floati na stolpec),
	// bounds: vrstica bbox (minX, minY, maxX, maxY) ali nullptr pri QuadOnly.
	// count = SliceCount, ki ga dobi shader.
	void Update( Reject reject, const float* verts01, const float* verts23, const float* bounds, int count,
	             int canvasW, int canvasH )
	{
		count = std::max( count, 0 );
		const size_t n = static_cast< size_t >( count ) * 4;
		if( valid && reject == lastReject && count == lastCount && canvasW == lastW && canvasH == lastH &&
		    SameFloats( last01, verts01, n ) && SameFloats( last23, verts23, n ) &&
		    ( reject == Reject::QuadOnly || SameFloats( lastBounds, bounds, n ) ) )
			return;

		lastReject = reject;
		lastCount  = count;
		lastW      = canvasW;
		lastH      = canvasH;
		last01.assign( verts01, verts01 + n );
		last23.assign( verts23, verts23 + n );
		if( reject == Reject::BoundingBox && bounds )
			lastBounds.assign( bounds, bounds + n );
		else
			lastBounds.clear();
		Build();
		valid = true;
	}

	// Veze teksturi na enoti 14/15 in nastavi uniforme na vezanem programu.
	void Bind( GLuint programId )
	{
		if( programId != program )
		{
			program   = programId;
			locCells  = glGetUniformLocation( program, "SliceGridCells" );
			locList   = glGetUniformLocation( program, "SliceGridList" );
			locScale  = glGetUniformLocation( program, "SliceGridScale" );
			locSize   = glGetUniformLocation( program, "SliceGridSize" );
		}
		// Aktivna enota ostane, kot je bila: ScopedTextureBinding vticnika ob
		// koncu odveze teksturo na TRENUTNO aktivni enoti.
		GLint activeUnit = GL_TEXTURE0;
		glGetIntegerv( GL_ACTIVE_TEXTURE, &activeUnit );
		glActiveTexture( GL_TEXTURE0 + kCellsUnit );
		glBindTexture( GL_TEXTURE_2D, cellsTexture );
		glActiveTexture( GL_TEXTURE0 + kListUnit );
		glBindTexture( GL_TEXTURE_2D, listTexture );
		glActiveTexture( static_cast< GLenum >( activeUnit ) );
		glUniform1i( locCells, kCellsUnit );
		glUniform1i( locList, kListUnit );
		glUniform1f( locScale, 1.0f / static_cast< float >( cellSize ) );
		glUniform2i( locSize, gridW, gridH );
	}

	// Odveze enoti 14/15 (SDK po ProcessOpenGL pricakuje privzeto stanje),
	// aktivna enota ostane, kot je bila.
	void Unbind()
	{
		GLint activeUnit = GL_TEXTURE0;
		glGetIntegerv( GL_ACTIVE_TEXTURE, &activeUnit );
		glActiveTexture( GL_TEXTURE0 + kListUnit );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glActiveTexture( GL_TEXTURE0 + kCellsUnit );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glActiveTexture( static_cast< GLenum >( activeUnit ) );
	}

	// Za bench in teste: koliko vnosov je v seznamu in kaksna je mreza.
	int CellSize() const { return cellSize; }
	int GridWidth() const { return gridW; }
	int GridHeight() const { return gridH; }
	size_t ListEntries() const { return list.size(); }

private:
	static bool SameFloats( const std::vector< float >& a, const float* b, size_t n )
	{
		// memcmp namesto ==: NaN mora veljati za "enako", -0 in +0 pa ne.
		return a.size() == n && ( n == 0 || std::memcmp( a.data(), b, n * sizeof( float ) ) == 0 );
	}

	static constexpr double kMaxCoord     = 16384.0;
	static constexpr double kQuadMargin   = 4.0;
	static constexpr double kBoxMargin    = 1.0;
	static constexpr double kMinEdge      = 1.0;
	static constexpr double kMinSinAngle  = 0.17364817766693033;// sin(10 stopinj)
	static constexpr size_t kMaxEntries   = size_t( 1 ) << 21;  // 8 MB seznama

	// Ali je rezina "lepa" (glej komentar na vrhu): le take smejo v celice
	// po bbox, vse druge gredo v vse celice.
	static bool WellFormed( const double x[ 4 ], const double y[ 4 ] )
	{
		for( int k = 0; k < 4; ++k )
			if( !std::isfinite( x[ k ] ) || !std::isfinite( y[ k ] ) || std::fabs( x[ k ] ) > kMaxCoord ||
			    std::fabs( y[ k ] ) > kMaxCoord )
				return false;
		double ex[ 4 ], ey[ 4 ], len[ 4 ];
		for( int k = 0; k < 4; ++k )
		{
			ex[ k ]  = x[ ( k + 1 ) & 3 ] - x[ k ];
			ey[ k ]  = y[ ( k + 1 ) & 3 ] - y[ k ];
			len[ k ] = std::sqrt( ex[ k ] * ex[ k ] + ey[ k ] * ey[ k ] );
			if( !( len[ k ] >= kMinEdge ) )
				return false;
		}
		int sign = 0;
		for( int k = 0; k < 4; ++k )
		{
			const int    m = ( k + 1 ) & 3;
			const double c = ex[ k ] * ey[ m ] - ey[ k ] * ex[ m ];
			if( std::fabs( c ) < kMinSinAngle * len[ k ] * len[ m ] )
				return false;
			const int s = c > 0.0 ? 1 : -1;
			if( sign != 0 && s != sign )
				return false;
			sign = s;
		}
		return true;
	}

	void Build()
	{
		const int count = lastCount;
		// Velikost celice: najmanjsa potenca 2 (vsaj 8 px), pri kateri mreza
		// nima vec kot 65536 celic. 4K: 16 px, 240 x 135 celic.
		const bool canvasOk = lastW > 0 && lastH > 0 && lastW <= 16384 && lastH <= 16384;
		cellSize            = 8;
		gridW = gridH = 1;
		if( canvasOk )
		{
			while( ( ( lastW + cellSize - 1 ) / cellSize ) * static_cast< long long >( ( lastH + cellSize - 1 ) / cellSize ) > 65536 )
				cellSize *= 2;
			gridW = ( lastW + cellSize - 1 ) / cellSize;
			gridH = ( lastH + cellSize - 1 ) / cellSize;
		}

		// Obseg celic vsakega stolpca (vkljucno), ali "vse" (-1).
		struct Range
		{
			int x0, y0, x1, y1;// x0 > x1: nikjer
			bool all;
		};
		std::vector< Range > ranges( static_cast< size_t >( count ) );
		size_t               total = 0;
		const double         inv   = 1.0 / cellSize;
		for( int i = 0; i < count; ++i )
		{
			const size_t o = static_cast< size_t >( i ) * 4;
			double       minX, minY, maxX, maxY, margin;
			Range        r{ 0, 0, -1, -1, false };
			if( lastReject == Reject::BoundingBox )
			{
				minX   = lastBounds[ o + 0 ];
				minY   = lastBounds[ o + 1 ];
				maxX   = lastBounds[ o + 2 ];
				maxY   = lastBounds[ o + 3 ];
				margin = kBoxMargin;
				// NaN v bbox: shaderjeva primerjava ga ne zavrne nikjer.
				if( !( minX == minX ) || !( minY == minY ) || !( maxX == maxX ) || !( maxY == maxY ) )
					r.all = true;
				else if( minX > maxX || minY > maxY )
				{
					ranges[ static_cast< size_t >( i ) ] = r;// nikjer
					continue;
				}
			}
			else
			{
				const double x[ 4 ] = { last01[ o + 0 ], last01[ o + 2 ], last23[ o + 0 ], last23[ o + 2 ] };
				const double y[ 4 ] = { last01[ o + 1 ], last01[ o + 3 ], last23[ o + 1 ], last23[ o + 3 ] };
				margin               = kQuadMargin;
				if( !WellFormed( x, y ) )
					r.all = true;
				minX = std::min( std::min( x[ 0 ], x[ 1 ] ), std::min( x[ 2 ], x[ 3 ] ) );
				maxX = std::max( std::max( x[ 0 ], x[ 1 ] ), std::max( x[ 2 ], x[ 3 ] ) );
				minY = std::min( std::min( y[ 0 ], y[ 1 ] ), std::min( y[ 2 ], y[ 3 ] ) );
				maxY = std::max( std::max( y[ 0 ], y[ 1 ] ), std::max( y[ 2 ], y[ 3 ] ) );
			}
			if( r.all || !canvasOk )
			{
				r = Range{ 0, 0, gridW - 1, gridH - 1, true };
			}
			else
			{
				// Celice izven mreze se stisnejo na rob, kot jih stisne shader.
				auto cell = [ & ]( double v, int n ) {
					const double c = std::floor( v * inv );
					return static_cast< int >( std::min( std::max( c, 0.0 ), static_cast< double >( n - 1 ) ) );
				};
				r.x0 = cell( minX - margin, gridW );
				r.x1 = cell( maxX + margin, gridW );
				r.y0 = cell( minY - margin, gridH );
				r.y1 = cell( maxY + margin, gridH );
			}
			ranges[ static_cast< size_t >( i ) ] = r;
			total += static_cast< size_t >( r.x1 - r.x0 + 1 ) * static_cast< size_t >( r.y1 - r.y0 + 1 );
		}

		// Prevec vnosov (npr. veliko izrojenih rezin): ena celica z vsemi
		// stolpci po vrsti, torej natanko stara zanka.
		if( total > kMaxEntries )
		{
			gridW = gridH = 1;
			cellSize      = 1 << 15;
			for( Range& r : ranges )
				if( r.x0 <= r.x1 )
					r = Range{ 0, 0, 0, 0, true };
		}

		// Stetje, predpone, polnjenje: stolpci gredo v narascajocem vrstnem
		// redu, ker zunanja zanka tece po i.
		const size_t        cells = static_cast< size_t >( gridW ) * static_cast< size_t >( gridH );
		std::vector< int >  counts( cells, 0 );
		for( const Range& r : ranges )
			for( int cy = r.y0; cy <= r.y1; ++cy )
				for( int cx = r.x0; cx <= r.x1; ++cx )
					++counts[ static_cast< size_t >( cy ) * gridW + cx ];
		cellData.assign( cells * 2, 0 );
		int running = 0;
		for( size_t c = 0; c < cells; ++c )
		{
			cellData[ c * 2 + 0 ] = running;
			cellData[ c * 2 + 1 ] = 0;
			running += counts[ c ];
		}
		const size_t listRows = std::max< size_t >( 1, ( static_cast< size_t >( running ) + kListWidth - 1 ) / kListWidth );
		list.assign( listRows * kListWidth, 0 );
		for( int i = 0; i < count; ++i )
		{
			const Range& r = ranges[ static_cast< size_t >( i ) ];
			for( int cy = r.y0; cy <= r.y1; ++cy )
				for( int cx = r.x0; cx <= r.x1; ++cx )
				{
					const size_t c = static_cast< size_t >( cy ) * gridW + cx;
					list[ static_cast< size_t >( cellData[ c * 2 ] + cellData[ c * 2 + 1 ] ) ] = i;
					++cellData[ c * 2 + 1 ];
				}
		}
		list.resize( static_cast< size_t >( running ) );

		// Nalaganje. Tekstura seznama ima vedno vsaj eno vrstico. Aktivna
		// enota se vrne, kot je bila: vticnik Update() klice sredi svojega
		// nalaganja v SliceData in takoj zatem nalaga naprej v svojo enoto.
		std::vector< std::int32_t > padded( listRows * kListWidth, 0 );
		std::copy( list.begin(), list.end(), padded.begin() );
		GLint activeUnit = GL_TEXTURE0;
		glGetIntegerv( GL_ACTIVE_TEXTURE, &activeUnit );
		glActiveTexture( GL_TEXTURE0 + kCellsUnit );
		glBindTexture( GL_TEXTURE_2D, cellsTexture );
		// poravnava gostitelja se shrani in vrne (Arena morda nalaga z 1)
		GLint hostAlign = 4;
		glGetIntegerv( GL_UNPACK_ALIGNMENT, &hostAlign );
		glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_RG32I, gridW, gridH, 0, GL_RG_INTEGER, GL_INT, cellData.data() );
		glBindTexture( GL_TEXTURE_2D, listTexture );
		glTexImage2D( GL_TEXTURE_2D, 0, GL_R32I, kListWidth, static_cast< GLsizei >( listRows ), 0, GL_RED_INTEGER, GL_INT,
		              padded.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glPixelStorei( GL_UNPACK_ALIGNMENT, hostAlign );
		glActiveTexture( static_cast< GLenum >( activeUnit ) );
	}

	GLuint cellsTexture = 0, listTexture = 0;
	GLuint program      = 0;
	GLint  locCells = -1, locList = -1, locScale = -1, locSize = -1;

	bool                 valid      = false;
	Reject               lastReject = Reject::QuadOnly;
	int                  lastCount  = -1;
	int                  lastW = 0, lastH = 0;
	std::vector< float > last01, last23, lastBounds;

	int                         cellSize = 8;
	int                         gridW = 1, gridH = 1;
	std::vector< std::int32_t > cellData;
	std::vector< std::int32_t > list;
};
