
#include "FreeTypeFontRasterizer.h"
#include "FontImpl.h"
#include "LayerBitmapIntf.h"
#include "FreeType.h"
#if _WIN32
#include <corecrt_math_defines.h>
#else
#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <cmath>
#endif
#include "MsgIntf.h"
#include "FontSystem.h"
#include "YoghourtMotionFrame.h"
#include <algorithm>
#include <cstdlib>
#include <spdlog/spdlog.h>

extern void TVPUninitializeFreeFont();
extern FontSystem *TVPFontSystem;
extern const ttstr &TVPGetDefaultFontName();

static constexpr tjs_uint32 kStyleFlags = TVP_TF_ITALIC | TVP_TF_BOLD |
    TVP_TF_UNDERLINE | TVP_TF_STRIKEOUT;

// The limit must be 2 or more: the fallback face must not close Face.
static constexpr size_t kMaxOpenFaces = 4;

// Gets an open face with the size and the style of the current font.
tFreeTypeFace *FreeTypeFontRasterizer::SelectFace(const ttstr &name,
                                                  tjs_uint32 index) {
    auto found = std::find_if(Faces.begin(), Faces.end(), [&](const auto &face) {
        return face->GetFontName() == name;
    });
    if(found == Faces.end()) {
        yoghourt_telemetry::motion_frame::Scope timing("font.open");
        Faces.push_back(std::make_unique<tFreeTypeFace>(
            name, TVP_FACE_OPTIONS_FACE_INDEX(index)));
        found = Faces.end() - 1;
    }
    std::rotate(Faces.begin(), found, found + 1);
    if(Faces.size() > kMaxOpenFaces)
        Faces.pop_back();

    auto *face = Faces.front().get();
    face->SetHeight(std::abs(CurrentFont.Height));
    face->ClearOption(kStyleFlags | TVP_FACE_OPTIONS_NO_ANTIALIASING |
                      TVP_FACE_OPTIONS_NO_HINTING);
    face->SetOption(CurrentFont.Flags & kStyleFlags);
    return face;
}

tFreeTypeFace *FreeTypeFontRasterizer::SelectFallbackFace() {
    const ttstr &name = TVPGetDefaultFontName();
    if(Face->GetFontName() == name)
        return nullptr;
    // Index 0 would open face 0 of the default collection instead of its
    // chosen face.
    return SelectFace(name, TVPGetFontFaceIndex(name));
}

FreeTypeFontRasterizer::FreeTypeFontRasterizer() :
    RefCount(0), Face(nullptr), LastBitmap(nullptr) {
    AddRef();
}
FreeTypeFontRasterizer::~FreeTypeFontRasterizer() {
    // Close the faces before the FreeType library.
    Faces.clear();
    TVPUninitializeFreeFont();
}
void FreeTypeFontRasterizer::AddRef() { RefCount++; }
//---------------------------------------------------------------------------
void FreeTypeFontRasterizer::Release() {
    RefCount--;
    LastBitmap = nullptr;
    if(RefCount == 0)
        delete this;
}
//---------------------------------------------------------------------------
void FreeTypeFontRasterizer::ApplyFont(class tTVPNativeBaseBitmap *bmp,
                                       bool force) {
    if(bmp != LastBitmap || force) {
        ApplyFont(bmp->GetFont());
        LastBitmap = bmp;
    }
}
//---------------------------------------------------------------------------
void FreeTypeFontRasterizer::ApplyFont(const tTVPFont &font) {
    CurrentFont = font;
    ttstr stdname = TVPFontSystem->GetBeingFont(font.Face);
    // A font that is given as a file name has no face index.
    Face = SelectFace(stdname, font.Flags & TVP_TF_FONTFILE
                                   ? 0
                                   : TVPGetFontFaceIndex(stdname));
    LastBitmap = nullptr;
}
//---------------------------------------------------------------------------
void FreeTypeFontRasterizer::GetTextExtent(tjs_char ch, tjs_int &w,
                                           tjs_int &h) {
    if(Face) {
        tGlyphMetrics metrics{};
        if(Face->GetGlyphSizeFromCharcode(ch, metrics)) {
            w = metrics.CellIncX;
            h = metrics.CellIncY;
        } else {
            w = Face->GetHeight();
            h = w;
        }
    }
}
//---------------------------------------------------------------------------
tjs_int FreeTypeFontRasterizer::GetAscentHeight() {
    if(Face)
        return Face->GetAscent();
    return 0;
}
static bool isUnicodeSpace(char16_t ch) {
    return (ch >= 0x0009 && ch <= 0x000D) || ch == 0x0020 || ch == 0x0085 ||
        ch == 0x00A0 || ch == 0x1680 || (ch >= 0x2000 && ch <= 0x200A) ||
        ch == 0x2028 || ch == 0x2029 || ch == 0x202F || ch == 0x205F ||
        ch == 0x3000;
}
//---------------------------------------------------------------------------
tTVPCharacterData *
FreeTypeFontRasterizer::GetBitmap(const tTVPFontAndCharacterData &font,
                                  tjs_int aofsx, tjs_int aofsy) {
    if(font.Antialiased) {
        Face->ClearOption(TVP_FACE_OPTIONS_NO_ANTIALIASING);
    } else {
        Face->SetOption(TVP_FACE_OPTIONS_NO_ANTIALIASING);
    }
    if(font.Hinting) {
        Face->ClearOption(TVP_FACE_OPTIONS_NO_HINTING);
        // Face->SetOption( TVP_FACE_OPTIONS_FORCE_AUTO_HINTING );
    } else {
        Face->SetOption(TVP_FACE_OPTIONS_NO_HINTING);
        // Face->ClearOption( TVP_FACE_OPTIONS_FORCE_AUTO_HINTING );
    }
    tTVPCharacterData *data = Face->GetGlyphFromCharcode(font.Character);
    if(!data && !isUnicodeSpace(font.Character)) {
        if(auto *fallback = SelectFallbackFace())
            data = fallback->GetGlyphFromCharcode(font.Character);
    }
    if(data == nullptr) {
        data = Face->GetGlyphFromCharcode(Face->GetDefaultChar());
    }
    if(data == nullptr) {
        data = Face->GetGlyphFromCharcode(Face->GetFirstChar());
    }
    if(data == nullptr) {
        // A missing glyph must not abort the whole text draw. Return an empty
        // glyph that still advances one em, so the layout grid stays intact.
        static bool reported = false;
        if(!reported) {
            reported = true;
            spdlog::warn("font {} has no glyph for U+{:04X}; drawing blank",
                         Face->GetFontName().AsStdString(),
                         static_cast<unsigned>(font.Character));
        }
        tGlyphMetrics blank{};
        blank.CellIncX = blank.CellIncY = Face->GetHeight();
        data = new tTVPCharacterData(nullptr, 0, 0, 0, 0, 0, blank);
    }

    int cx = data->Metrics.CellIncX;
    int cy = data->Metrics.CellIncY;
    if(font.Font.Angle == 0) {
        data->Metrics.CellIncX = cx;
        data->Metrics.CellIncY = 0;
    } else if(font.Font.Angle == 2700) {
        data->Metrics.CellIncX = 0;
        data->Metrics.CellIncY = cx;
    } else {
        double angle = font.Font.Angle * (M_PI / 1800);
        data->Metrics.CellIncX = static_cast<tjs_int>(std::cos(angle) * cx);
        data->Metrics.CellIncY = static_cast<tjs_int>(-std::sin(angle) * cx);
    }

    data->Antialiased = font.Antialiased;
    data->FullColored = false;
    data->Blured = font.Blured;
    data->BlurWidth = font.BlurWidth;
    data->BlurLevel = font.BlurLevel;
    data->OriginX += aofsx; // for vertical text
                            //	data->OriginY += aofsy;

    // apply blur
    if(font.Blured)
        data->Blur(); // nasty ...
    return data;
}
//---------------------------------------------------------------------------
void FreeTypeFontRasterizer::GetGlyphDrawRect(const ttstr &text,
                                              tTVPRect &area) {
    // アンチエイリアスとヒンティングは有効にする
    Face->ClearOption(TVP_FACE_OPTIONS_NO_ANTIALIASING);
    Face->ClearOption(TVP_FACE_OPTIONS_NO_HINTING);

    area.left = area.top = area.right = area.bottom = 0;
    tjs_int offsetx = 0;
    tjs_int offsety = 0;
    tjs_uint len = text.length();
    for(tjs_uint i = 0; i < len; i++) {
        tjs_char ch = text[i];
        tjs_int ax, ay;
        tTVPRect rt(0, 0, 0, 0);
        bool result = Face->GetGlyphRectFromCharcode(rt, ch, ax, ay);
        if(result == false)
            result = Face->GetGlyphRectFromCharcode(rt, Face->GetDefaultChar(),
                                                    ax, ay);
        if(result == false)
            result = Face->GetGlyphRectFromCharcode(rt, Face->GetFirstChar(),
                                                    ax, ay);
        if(result) {
            rt.add_offsets(offsetx, offsety);
            if(i != 0) {
                area.do_union(rt);
            } else {
                area = rt;
            }
        }
        offsetx += ax;
        offsety = 0;
    }
}
