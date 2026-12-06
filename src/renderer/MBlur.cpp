#ifndef LIBRW
#define WITHD3D
#endif
#include "common.h"
#ifndef LIBRW
#include <d3d8caps.h>
#endif

#include "main.h"
#include "RwHelper.h"
#include "Timer.h"
#include "Camera.h"
#include "MBlur.h"
#ifdef PSP
#include "../skel/psp/psptune.h"
#endif
#include "postfx.h"

// Originally taken from RW example 'mblur'

RwRaster *CMBlur::pFrontBuffer;
bool CMBlur::ms_bJustInitialised;
bool CMBlur::ms_bScaledBlur;
bool CMBlur::BlurOn;

static RwIm2DVertex Vertex[4];
static RwImVertexIndex Index[6] = { 0, 1, 2, 0, 2, 3 };

#ifndef LIBRW
extern "C" D3DCAPS8 _RwD3D8DeviceCaps;
#endif
RwBool
CMBlur::MotionBlurOpen(RwCamera *cam)
{
#ifdef PSP
	// no copy of the screen (VRAM is tight): the GE backend does the trails
	// (pspMotionBlurFrame). BlurOn is the menu's Trails setting and stays
	// as it is: setting it false here (called at start and when the option
	// is switched on) made the option impossible to turn on.
	return TRUE;
#endif
#ifdef EXTENDED_COLOURFILTER
	CPostFX::Open(cam);
	return TRUE;
#else
#ifdef GTA_PS2
	RwRect rect = {0, 0, 0, 0};
	
	if (pFrontBuffer)
		return TRUE;
	
	BlurOn = true;
	
	rect.w = RwRasterGetWidth(RwCameraGetRaster(cam));
	rect.h = RwRasterGetHeight(RwCameraGetRaster(cam));
	
	pFrontBuffer = RwRasterCreate(0, 0, 0, rwRASTERDONTALLOCATE|rwRASTERTYPECAMERATEXTURE);
	if (!pFrontBuffer)
	{
		printf("Error creating raster\n");
		return FALSE;
	}
	
	RwRaster *raster = RwRasterSubRaster(pFrontBuffer, RwCameraGetRaster(cam), &rect);
	if (!raster)
	{
		RwRasterDestroy(pFrontBuffer);
		pFrontBuffer = NULL;
		printf("Error subrastering\n");
		return FALSE;
	}
	
	CreateImmediateModeData(cam, &rect);
#else
	RwRect rect = { 0, 0, 0, 0 };

	if(pFrontBuffer)
		MotionBlurClose();
	
#ifndef LIBRW
	extern void _GetVideoMemInfo(LPDWORD total, LPDWORD avaible);
	DWORD total, avaible;
	
	_GetVideoMemInfo(&total, &avaible);
	debug("Available video memory %d\n", avaible);
#endif
		
	if(BlurOn)
	{
		uint32 width  = Pow(2.0f, int32(log2(RwRasterGetWidth (RwCameraGetRaster(cam))))+1);
		uint32 height = Pow(2.0f, int32(log2(RwRasterGetHeight(RwCameraGetRaster(cam))))+1);
		uint32 depth  = RwRasterGetDepth(RwCameraGetRaster(cam));
		
#ifndef LIBRW
		extern DWORD _dwMemTotalVideo;
		if ( _RwD3D8DeviceCaps.MaxTextureWidth >= width && _RwD3D8DeviceCaps.MaxTextureHeight >= height )
		{
			total = _dwMemTotalVideo - 3 *
				( RwRasterGetDepth(RwCameraGetRaster(cam))
				* RwRasterGetHeight(RwCameraGetRaster(cam))
				* RwRasterGetWidth(RwCameraGetRaster(cam)) / 8 );
			BlurOn = total >= height*width*(depth/8) + (12*1024*1024) /*12 MB*/;
		}
		else
			BlurOn = false;
#endif
		
		if ( BlurOn )
		{
			ms_bScaledBlur = false;
			rect.w = width;
			rect.h = height;
			
			pFrontBuffer = RwRasterCreate(rect.w, rect.h, depth, rwRASTERTYPECAMERATEXTURE);
			if ( !pFrontBuffer )
			{
				debug("MBlurOpen can't create raster.");
				BlurOn = false;
				rect.w = RwRasterGetWidth(RwCameraGetRaster(cam));
				rect.h = RwRasterGetHeight(RwCameraGetRaster(cam));
			}
			else
				ms_bJustInitialised = true;
		}
		else
		{
			rect.w = RwRasterGetWidth(RwCameraGetRaster(cam));
			rect.h = RwRasterGetHeight(RwCameraGetRaster(cam));
		}
		
#ifndef LIBRW
		_GetVideoMemInfo(&total, &avaible);
		debug("Available video memory %d\n", avaible);
#endif
		CreateImmediateModeData(cam, &rect);
	}
	else
	{
		rect.w = RwRasterGetWidth(RwCameraGetRaster(cam));
		rect.h = RwRasterGetHeight(RwCameraGetRaster(cam));
		CreateImmediateModeData(cam, &rect);
	}
	
	return TRUE;
#endif
#endif
}

RwBool
CMBlur::MotionBlurClose(void)
{
#ifdef EXTENDED_COLOURFILTER
	CPostFX::Close();
#else
	if(pFrontBuffer){
		RwRasterDestroy(pFrontBuffer);
		pFrontBuffer = nil;
		
		return TRUE;
	}
#endif
	return FALSE;
}

void
CMBlur::CreateImmediateModeData(RwCamera *cam, RwRect *rect)
{
	float zero, xmax, ymax;

	if(RwRasterGetDepth(RwCameraGetRaster(cam)) == 16){
		zero = HALFPX;
		xmax = rect->w + HALFPX;
		ymax = rect->h + HALFPX;
	}else{
		zero = -HALFPX;
		xmax = rect->w - HALFPX;
		ymax = rect->h - HALFPX;
	}

	RwIm2DVertexSetScreenX(&Vertex[0], zero);
	RwIm2DVertexSetScreenY(&Vertex[0], zero);
	RwIm2DVertexSetScreenZ(&Vertex[0], RwIm2DGetNearScreenZ());
	RwIm2DVertexSetCameraZ(&Vertex[0], RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetRecipCameraZ(&Vertex[0], 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetU(&Vertex[0], 0.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetV(&Vertex[0], 0.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetIntRGBA(&Vertex[0], 255, 255, 255, 255);

	RwIm2DVertexSetScreenX(&Vertex[1], zero);
	RwIm2DVertexSetScreenY(&Vertex[1], ymax);
	RwIm2DVertexSetScreenZ(&Vertex[1], RwIm2DGetNearScreenZ());
	RwIm2DVertexSetCameraZ(&Vertex[1], RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetRecipCameraZ(&Vertex[1], 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetU(&Vertex[1], 0.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetV(&Vertex[1], 1.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetIntRGBA(&Vertex[1], 255, 255, 255, 255);

	RwIm2DVertexSetScreenX(&Vertex[2], xmax);
	RwIm2DVertexSetScreenY(&Vertex[2], ymax);
	RwIm2DVertexSetScreenZ(&Vertex[2], RwIm2DGetNearScreenZ());
	RwIm2DVertexSetCameraZ(&Vertex[2], RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetRecipCameraZ(&Vertex[2], 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetU(&Vertex[2], 1.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetV(&Vertex[2], 1.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetIntRGBA(&Vertex[2], 255, 255, 255, 255);

	RwIm2DVertexSetScreenX(&Vertex[3], xmax);
	RwIm2DVertexSetScreenY(&Vertex[3], zero);
	RwIm2DVertexSetScreenZ(&Vertex[3], RwIm2DGetNearScreenZ());
	RwIm2DVertexSetCameraZ(&Vertex[3], RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetRecipCameraZ(&Vertex[3], 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetU(&Vertex[3], 1.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetV(&Vertex[3], 0.0f, 1.0f/RwCameraGetNearClipPlane(cam));
	RwIm2DVertexSetIntRGBA(&Vertex[3], 255, 255, 255, 255);
}

void
CMBlur::MotionBlurRender(RwCamera *cam, uint32 red, uint32 green, uint32 blue, uint32 blur, int32 type, uint32 bluralpha)
{
#ifdef EXTENDED_COLOURFILTER
	CPostFX::Render(cam, red, green, blue, blur, type, bluralpha);
#else
	PUSH_RENDERGROUP("CMBlur::MotionBlurRender");
	RwRGBA color = { (RwUInt8)red, (RwUInt8)green, (RwUInt8)blue, (RwUInt8)blur };
#if defined(GTA_PS2)
	if( pFrontBuffer )
		OverlayRender(cam, pFrontBuffer, color, type, bluralpha);
#elif defined(PSP)
	// no copy of the screen on the PSP: the trails are done by the GE
	// backend (rw::psp::motionBlur, skel/psp/psp.cpp pspMotionBlurFrame)
	OverlayRender(cam, nil, color, type, bluralpha);
#else
	if(BlurOn){
		if(pFrontBuffer){
			if(ms_bJustInitialised)
				ms_bJustInitialised = false;
			else
				OverlayRender(cam, pFrontBuffer, color, type, bluralpha);
		}
		RwRasterPushContext(pFrontBuffer);
		RwRasterRenderFast(RwCameraGetRaster(cam), 0, 0);
		RwRasterPopContext();
	}else{
		OverlayRender(cam, nil, color, type, bluralpha);
	}
#endif
	POP_RENDERGROUP();
#endif
}

// The previous frame is blended over the new one. Per logical frame that is, for each
// channel, F = keep*G + pass*C + white, G the previous frame and C the new one. A
// rendered frame is only a part of a logical frame, so it gets that map to the power of
// the part: G keeps keep^l, C and the white get (1-keep^l)/(1-keep) of theirs. That way
// the trail fades at the same rate at any frame rate instead of per rendered frame. The
// weights are rounded to the 8 bits a colour has and the part is taken from the rounded
// keep, so the frames end up at the same brightness as they do per logical frame. Cut
// off instead, keep is a little short each frame and at a high frame rate, where it is
// close to 1, the picture goes dark. A single quad cannot scale each channel of C on
// its own, so it takes three: darken C, add G, add the white. strength shortens the
// trail: the frame is taken as 1/strength as long, so the previous frames fade out that
// much sooner while the colour the overlay gives the picture is kept.
void
CMBlur::RenderTrail(RwIm2DVertex *quad, RwRaster *ghost, const float *keep, const float *pass, const float *white, float strength)
{
	float length = CTimer::GetRenderFrameLength()/strength;
	int32 k[3], p[3], w[3];
	int i;

	for(i = 0; i < 3; i++){
		int32 kept = Min((int32)(Pow(keep[i], length)*255.0f + 0.5f), 254);
		float part = keep[i] < 1.0f ? (1.0f - kept/255.0f)/(1.0f - keep[i]) : length;
		k[i] = kept;
		p[i] = Min((int32)(pass[i]*part*255.0f + 0.5f), 255);
		w[i] = Min((int32)(white[i]*part*255.0f + 0.5f), 255);
	}

	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	// the ghost pass adds colour whatever its alpha is, so no alpha test on it
	SetAlphaTest(0);

	// what the new frame keeps
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
	for(i = 0; i < 4; i++)
		RwIm2DVertexSetIntRGBA(&quad[i], p[0], p[1], p[2], 255);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDZERO);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDSRCCOLOR);
	RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, quad, 4, Index, 6);

	// plus what is left of the previous one
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, ghost);
	for(i = 0; i < 4; i++)
		RwIm2DVertexSetIntRGBA(&quad[i], k[0], k[1], k[2], 255);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDONE);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDONE);
	RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, quad, 4, Index, 6);

	// plus the white
	if(w[0] > 0 || w[1] > 0 || w[2] > 0){
		RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
		for(i = 0; i < 4; i++)
			RwIm2DVertexSetIntRGBA(&quad[i], w[0], w[1], w[2], 255);
		RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, quad, 4, Index, 6);
	}

	RestoreAlphaTest();
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
}

#ifdef PSP
// The PS2 colour filter: five rounds of  c = d*(1-a) + c*2f*a + 2*c*f  with
// the time cycle's blur colour f and a = 30/255. That's linear in the screen
// colour, so it is one gain per channel, which the GE applies without reading
// the screen into a texture:
//   gain > 1: a flat quad of colour (gain-1) with blending src*dst + dst
//   gain < 1: a flat quad of colour gain with blending dst*src
// (two full screen fills at most, about half a millisecond of GE time)
static float
Ps2FilterGain(float f)
{
	const float a = 30.0f/255.0f;
	float twof = Min(2.0f*f, 1.0f);
	float c = 1.0f;
	for(int i = 0; i < 5; i++)
		c = Min((1.0f - a) + c*twof*a + 2.0f*c*f, 4.0f);
	return c;
}

static void
FilterQuad(RwIm2DVertex *v, int r, int g, int b, int srcblend, int dstblend)
{
	for(int i = 0; i < 4; i++)
		RwIm2DVertexSetIntRGBA(&v[i], r, g, b, 255);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)(uintptr)srcblend);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)(uintptr)dstblend);
	RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, v, 4, Index, 6);
}

void
CMBlur::Ps2ColourFilter(RwCamera *cam, int r, int g, int b, bool exact)
{
	static RwIm2DVertex fv[4];
	{
		RwRaster *ras = RwCameraGetRaster(cam);
		float w = RwRasterGetWidth(ras), h = RwRasterGetHeight(ras);
		float nz = RwIm2DGetNearScreenZ(), rz = 1.0f/RwCameraGetNearClipPlane(cam);
		float xs[4] = { 0.0f, 0.0f, w, w }, ys[4] = { 0.0f, h, h, 0.0f };
		for(int i = 0; i < 4; i++){
			RwIm2DVertexSetScreenX(&fv[i], xs[i]);
			RwIm2DVertexSetScreenY(&fv[i], ys[i]);
			RwIm2DVertexSetScreenZ(&fv[i], nz);
			RwIm2DVertexSetCameraZ(&fv[i], RwCameraGetNearClipPlane(cam));
			RwIm2DVertexSetRecipCameraZ(&fv[i], rz);
		}
	}
	// the blur colour moves a little from frame to frame, the gain makes
	// that visible: smooth it
	static float sr = -1.0f, sg, sb;
	if(sr < 0.0f){ sr = r; sg = g; sb = b; }
	sr += (r - sr)*0.1f; sg += (g - sg)*0.1f; sb += (b - sb)*0.1f;
	float gr = Ps2FilterGain(sr/255.0f), gg = Ps2FilterGain(sg/255.0f), gb = Ps2FilterGain(sb/255.0f);
	if(!exact){
		// "LCS": the same brightness, half the tint (keeps the sky blue)
		float avg = (gr + gg + gb)/3.0f;
		gr = avg + (gr - avg)*0.5f;
		gg = avg + (gg - avg)*0.5f;
		gb = avg + (gb - avg)*0.5f;
	}

	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	if(gr > 1.0f || gg > 1.0f || gb > 1.0f)
		FilterQuad(fv, (int)Clamp((gr-1.0f)*255.0f, 0.0f, 255.0f), (int)Clamp((gg-1.0f)*255.0f, 0.0f, 255.0f),
			(int)Clamp((gb-1.0f)*255.0f, 0.0f, 255.0f), rwBLENDDESTCOLOR, rwBLENDONE);
	if(gr < 1.0f || gg < 1.0f || gb < 1.0f)
		FilterQuad(fv, (int)(Min(gr, 1.0f)*255.0f), (int)(Min(gg, 1.0f)*255.0f), (int)(Min(gb, 1.0f)*255.0f),
			rwBLENDZERO, rwBLENDSRCCOLOR);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
}
#endif

void
CMBlur::OverlayRender(RwCamera *cam, RwRaster *raster, RwRGBA color, int32 type, int32 bluralpha)
{
	int r, g, b, a;

	r = color.red;
	g = color.green;
	b = color.blue;
	a = color.alpha;

	DefinedState();
#ifdef PSP
	// colour_filter: 0 off, 1 PC (the flat tint below), 2 LCS (PS2 brightness,
	// half its tint), 3 PS2 (the console's filter)
	// (with Trails on, the PC's trails below instead)
	if(!BlurOn && type == MOTION_BLUR_LIGHT_SCENE && pspTune.colourFilter != 1){
		if(pspTune.colourFilter >= 2)
			Ps2ColourFilter(cam, r, g, b, pspTune.colourFilter == 3);
		return;
	}
#endif

	switch(type)
	{
	case MOTION_BLUR_SECURITY_CAM:
		r = 0;
		g = 255;
		b = 0;
		a = 128;
		break;
	case MOTION_BLUR_INTRO:
		r = 100;
		g = 220;
		b = 230;
		a = 158;
		break;
	case MOTION_BLUR_INTRO2:
		r = 80;
		g = 255;
		b = 230;
		a = 138;
		break;
	case MOTION_BLUR_INTRO3:
		r = 255;
		g = 60;
		b = 60;
		a = 200;
		break;
	case MOTION_BLUR_INTRO4:
		r = 255;
		g = 180;
		b = 180;
		a = 128;
		break;
	}

#ifdef PSP
	if(BlurOn){
		// Trails, as on the PC: the previous frame, tinted with the colour,
		// blended over the new one with its alpha, then white with
		// bluralpha/2 (at least 30) over that, and the result kept for the
		// next frame. The previous frame is the GE backend's copy in VRAM
		// (rw::psp::motionBlur, done once a frame in pspMotionBlurFrame
		// together with the speed trails).
		extern void pspTrailsRequest(int r, int g, int b, int a, int white);
		int white = bluralpha/2;
		if(white < 30)
			white = 30;
		pspTrailsRequest(r, g, b, a, white);
		return;
	}
#endif

	RwRenderStateSet(rwRENDERSTATETEXTUREFILTER, (void*)rwFILTERNEAREST);
	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)FALSE);

#ifdef PSP
	// Trails off: the PC's flat tint at 60%
	if(true){
#else
	if(!BlurOn){
#endif
		r = Min(r*0.6f, 255.0f);
		g = Min(g*0.6f, 255.0f);
		b = Min(b*0.6f, 255.0f);
		if(type != MOTION_BLUR_SNIPER)
			a = Min(a*0.6f, 255.0f);
		// game clamps to 255 here, but why?
		RwIm2DVertexSetIntRGBA(&Vertex[0], r, g, b, a);
		RwIm2DVertexSetIntRGBA(&Vertex[1], r, g, b, a);
		RwIm2DVertexSetIntRGBA(&Vertex[2], r, g, b, a);
		RwIm2DVertexSetIntRGBA(&Vertex[3], r, g, b, a);

		RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
		RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
		RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
		RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
		RwIm2DRenderIndexedPrimitive(rwPRIMTYPETRILIST, Vertex, 4, Index, 6);
	}else{
		// the previous frame, tinted, with alpha a over the new one and then some white
		// on top, see RenderTrail
		int32 whiteAlpha = bluralpha/2;
		if(whiteAlpha < 30)
			whiteAlpha = 30;
		float alpha = a/255.0f;
		float lit = 1.0f - whiteAlpha/255.0f;
		float keep[3] = { lit*alpha*r/255.0f, lit*alpha*g/255.0f, lit*alpha*b/255.0f };
		float pass[3] = { lit*(1.0f - alpha), lit*(1.0f - alpha), lit*(1.0f - alpha) };
		float white[3] = { 1.0f - lit, 1.0f - lit, 1.0f - lit };
		RenderTrail(Vertex, raster, keep, pass, white, 1.0f);
	}

	RwRenderStateSet(rwRENDERSTATEFOGENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATEZTESTENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATEZWRITEENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATETEXTURERASTER, nil);
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)FALSE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
}
