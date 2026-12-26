PORTNAME=	sinusoidale
DISTVERSION=	1.4.0
CATEGORIES=	audio
MASTER_SITES=	LOCAL/sinusoidale
DISTFILES=	${PORTNAME}-${DISTVERSION}.tar.gz

MAINTAINER=	sinusoidale@localhost
COMMENT=	Digital audio workstation (DAW)
WWW=		https://example.org/sinusoidale

LICENSE=	MIT
LICENSE_FILE=	${WRKSRC}/LICENSE

LIB_DEPENDS=	liblilv-0.so:audio/lilv \
		libsndfile.so:audio/libsndfile
RUN_DEPENDS=	dejavu>0:x11-fonts/dejavu

USES=		cmake compiler:c++17-lang gl pkgconfig sdl
USE_GL=		gl
USE_SDL=	sdl2

CMAKE_BUILD_TYPE=	Release

# Para compilar a partir do diretório de código local, sem baixar o tarball:
#   make DISTDIR=/caminho/para/a/pasta/com/o/tarball

.include <bsd.port.mk>
