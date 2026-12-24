
#ifndef __FREE_TYPE_FONT_RASTERIZER_H__
#define __FREE_TYPE_FONT_RASTERIZER_H__

#include "tjsCommHead.h"
#include "CharacterData.h"
#include "FontRasterizer.h"

#include <memory>
#include <vector>

class FreeTypeFontRasterizer : public FontRasterizer {
    tjs_int RefCount;
    // Open faces, most recently used first. Scripts can change the font for
    // each character, and to open a face takes some milliseconds.
    std::vector<std::unique_ptr<class tFreeTypeFace>> Faces;
    class tFreeTypeFace *Face; //!< Faceオブジェクト (owned by Faces)
    class tTVPNativeBaseBitmap *LastBitmap;
    tTVPFont CurrentFont;
    class tFreeTypeFace *SelectFace(const ttstr &name, tjs_uint32 index);
    class tFreeTypeFace *SelectFallbackFace();

public:
    FreeTypeFontRasterizer();
    ~FreeTypeFontRasterizer() override;
    void AddRef() override;
    void Release() override;
    void ApplyFont(class tTVPNativeBaseBitmap *bmp, bool force) override;
    void ApplyFont(const struct tTVPFont &font) override;
    void GetTextExtent(tjs_char ch, tjs_int &w, tjs_int &h) override;
    tjs_int GetAscentHeight() override;
    tTVPCharacterData *GetBitmap(const tTVPFontAndCharacterData &font,
                                 tjs_int aofsx, tjs_int aofsy) override;
    void GetGlyphDrawRect(const ttstr &text, struct tTVPRect &area) override;
};

#endif // __FREE_TYPE_FONT_RASTERIZER_H__
