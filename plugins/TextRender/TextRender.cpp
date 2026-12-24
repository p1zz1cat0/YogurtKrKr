/**
 * @file      textrender.cc
 * @author    Hikaru Terazono (3c1u) <3c1u@vulpesgames.tokyo>
 * @brief     Drop-in replacement for TextRender.dll.
 * @date      2020-08-16
 *
 * @copyright Copyright (c) 2020 Hikaru Terazono. All rights reserved.
 *
 */

// Source: https://github.com/3c1u/TextRender (commit 2fe2957), dual-licensed
// MIT or Apache-2.0. Yoghourt uses it under the MIT License; the full text is
// in docs/TEXTRENDER_LICENSE.txt. The upstream is a work in progress, not the
// original TextRender.dll.

#include "ncbind.hpp"
#include "common/PluginSafety.h"
#include "FontRasterizer.h"
#include "LayerBitmapIntf.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#define NCB_MODULE_NAME TJS_W("TextRender.dll")

extern "C" void TVPTextRenderPluginAnchor() {}
extern FontRasterizer *GetCurrentRasterizer();

#include "TextRender/ScriptValues.hpp"
#include "TextRender/Markup.hpp"
#include "TextRender/Glyphs.hpp"
#include "TextRender/Timeline.hpp"
#include "TextRender/DelaySort.hpp"

#define property_accessor(name, type, storage)                                 \
    type get_##name() const { return storage; }                                \
    void set_##name(type v) { storage = v; }

#define property_accessor_cast(name, type, cast, storage)                      \
    cast get_##name() const { return cast(storage); }                          \
    void set_##name(cast v) { storage = type(v); }

#define property_accessor_string(name, storage)                                \
    tTJSVariant get_##name() const { return tTJSVariant(storage); }            \
    void set_##name(tTJSVariant v) {                                           \
        auto s = v.AsStringNoAddRef();                                         \
        storage = ttstr(s);                                                    \
    }

#define property_delegate(name) NCB_PROPERTY(name, get_##name, set_##name);

static int coordinate(int64_t value);

class TextRenderBase {
public:
    bool render(tTJSString text, int autoIndent, int diff, int all,
                bool same);
    void setRenderSize(int width, int height);
    void setDefault(tTJSVariant defaultSettings);
    void setOption(tTJSVariant options);
    tTJSVariant getCharacters(int start, int count);
    void clear();
    void done();

    void newline();
    int calcLineOffset(int index);
    int get_renderLines() const { return static_cast<int>(m_lines.size()); }
    int get_maxScrollLine() const;
    int get_maxScrollOffset() const { return coordinate(int64_t(m_boxHeight) - m_bottom); }

    void resetFont() { resetStyle(); }
    void resetStyle() { m_state = m_default; }
    tTJSVariant getKeyWait();
    void setKeyWait(tTJSVariant) { TVPThrowExceptionMessage(TJS_W("TextRender: unsupported keyWait")); }
    int calcShowCount(double elapsed);
    double get_timeScale() const { return m_timeScale; }
    void set_timeScale(double value) {
        if(!std::isfinite(value) || value < 0) {
            TVPThrowExceptionMessage(TJS_W("TextRender: invalid timeScale"));
        }
        m_timeScale = value;
    }

    // property accessor
    property_accessor(vertical, bool, m_vertical);

    property_accessor(bold, bool, m_state.bold);
    property_accessor(italic, bool, m_state.italic);
    property_accessor_string(face, m_state.face);
    property_accessor(fontSize, int, m_state.fontSize);
    property_accessor(fontScale, double, m_state.fontScale);
    property_accessor_cast(chColor, RgbColor, tjs_int, m_state.chColor);
    property_accessor(rubySize, int, m_state.rubySize);
    property_accessor(rubyOffset, int, m_state.rubyOffset);
    property_accessor(shadow, bool, m_state.shadow);
    property_accessor_cast(shadowColor, RgbColor, tjs_int, m_state.shadowColor);
    property_accessor(edge, bool, m_state.edge);
    property_accessor(lineSpacing, int, m_state.lineSpacing);
    property_accessor(pitch, int, m_state.pitch);
    property_accessor(lineSize, int, m_state.lineSize);
    property_accessor(align, int, m_state.align);

    property_accessor(renderOver, bool, m_renderOver);
    double get_renderDelay() const { return m_renderDelay * m_timeScale; }
    void set_renderDelay(double value) {
        if(!std::isfinite(value) || value < 0) {
            TVPThrowExceptionMessage(TJS_W("TextRender: invalid renderDelay"));
        }
        m_renderDelay = value;
    }
    // Bounds of the rendered text. done() sets them.
    property_accessor(renderLeft, int, m_left);
    property_accessor(renderRight, int, m_right);
    property_accessor(renderTop, int, m_top);
    property_accessor(renderBottom, int, m_bottom);
    property_accessor(renderText, ttstr, m_renderText);
    int get_renderCount() const { return m_renderText.length(); }
    void set_renderCount(int) { TVPThrowExceptionMessage(TJS_W("TextRender: read-only renderCount")); }

    property_accessor(defaultBold, bool, m_default.bold);
    property_accessor(defaultItalic, bool, m_default.italic);
    property_accessor_string(defaultFace, m_default.face);
    property_accessor(defaultFontSize, int, m_default.fontSize);
    property_accessor(defaultFontScale, float, m_default.fontScale);
    property_accessor_cast(defaultChColor, RgbColor, tjs_int,
                           m_default.chColor);
    property_accessor(defaultRubySize, int, m_default.rubySize);
    property_accessor(defaultRubyOffset, int, m_default.rubyOffset);
    property_accessor(defaultShadow, bool, m_default.shadow);
    property_accessor_cast(defaultShadowColor, RgbColor, tjs_int,
                           m_default.shadowColor);
    property_accessor(defaultEdge, bool, m_default.edge);
    property_accessor(defaultLineSpacing, int, m_default.lineSpacing);
    property_accessor(defaultPitch, int, m_default.pitch);
    property_accessor(defaultLineSize, int, m_default.lineSize);
    property_accessor(defaultAlign, int, m_default.align);
    property_accessor(defaultValign, int, m_default.valign);

private:
    TextRenderOptions m_options;
    TextRenderState m_default;
    TextRenderState m_state;
    int m_presetSize = m_default.fontSize;
    bool m_vertical = false;
    bool m_renderOver = false;
    double m_renderDelay = 0;
    double m_timeScale = 1;
    ttstr m_renderText;

    struct PendingRuby {
        ttstr text;
        ttstr bases;
        int remaining = 0;
    } m_ruby;

    int m_boxWidth = 0;
    int m_boxHeight = 0;

    int m_x = 0;
    int m_y = 0;

    // m_indent stays after done(). The other auto-indent state is for one
    // render() call only (textrender.dll keeps it in locals).
    int m_indent = 0;

    struct LineInfo {
        int top;
        int thickness; // largest font size in the line, no line spacing
        size_t end;
    };
    std::vector<LineInfo> m_lines;
    size_t m_alignedLines = 0;
    size_t lineStart() const { return m_lines.empty() ? 0 : m_lines.back().end; }
    int m_left = 0;
    int m_top = 0;
    int m_right = 0;
    int m_bottom = 0;
    int m_shiftY = 0; // valign move of the glyphs
    std::vector<CharacterInfo> m_characters{};
    std::vector<CharacterInfo> m_buffer{};

    bool breakLine();
    bool flush(bool force = false);
    void commit(size_t first, size_t last);
    void applyAlignment();
    void updateBounds();
};

#include "TextRender/LineLayout.hpp"

bool TextRenderBase::render(tTJSString text, int autoIndent, int diff, int all, bool same) {
    if(!flush()) return false;
    if(!same) {
        for(auto &ch : m_characters) ch.delay = 0;
        m_renderDelay = 0;
    }
    Timeline track(m_characters, m_buffer, diff, all);
    AutoIndent indent{autoIndent};
    Glyphs glyphs(m_state);

    auto place = [&](CharacterInfo info) {
        if(!m_buffer.empty() && !keepWithNext(m_buffer.back()) && !flush()) return false;
        if(m_characters.size() + m_buffer.size() >=
           pluginSafety::kDefaultSingleAllocationLimit / sizeof(CharacterInfo))
            TVPThrowExceptionMessage(TJS_W("TextRender: too many characters"));
        double scale = m_options.widthTimeScale ?
            double(std::max(info.cw, 0)) / std::max(info.size, 1) : 1;
        info.delay = track.advance(scale);
        indent.mark(info, m_options);
        m_buffer.push_back(std::move(info));
        return true;
    };

    auto append = [&](tjs_char ch) {
        // The DLL counts UTF-16 code units, including each surrogate half.
        if(!m_ruby.remaining && !m_ruby.text.GetLen() && !m_ruby.bases.GetLen())
            return place(glyphs.glyph(ch));
        if(m_ruby.bases.GetLen() >= pluginSafety::kDefaultSingleAllocationLimit / sizeof(CharacterInfo))
            TVPThrowExceptionMessage(TJS_W("TextRender: ruby group too large"));
        m_ruby.bases += ch;
        if(m_ruby.remaining > 0) {
            --m_ruby.remaining;
            return true;
        }
        auto group = glyphs.group(m_ruby.bases, m_ruby.text);
        m_ruby = {};
        for(auto &base : group)
            if(!place(std::move(base))) return false;
        return true;
    };

    auto lines = [&](int count) {
        if(!flush()) return false;
        if(count > int(pluginSafety::kDefaultSingleAllocationLimit / sizeof(LineInfo)))
            TVPThrowExceptionMessage(TJS_W("TextRender: too many line breaks"));
        for(int i = 0; i < count; ++i)
            if(!breakLine()) return false;
        return true;
    };

    Markup input(text);
    bool fits = true;
    while(fits && !input.empty()) {
        auto ch = input.take();
        switch(ch) {
            case '\n':
                fits = lines(1);
                indent.lineStart = true;
                break;
            case '%': {
                auto code = input.take();
                if(code == 'n') {
                    int count = input.lineBreaks();
                    if(!m_options.ignoreXr) fits = lines(count);
                } else if(code == 'r') {
                    resetFont();
                    glyphs.invalidate();
                } else if(std::basic_string_view<tjs_char>(TJS_W("dawtD")).contains(code)) {
                    auto field = input.field();
                    int value = Markup::number(field);
                    if(!m_options.ignoreDelay) track.command(code, value, field.empty());
                } else {
                    input.style(code, m_state, m_default, m_presetSize);
                    glyphs.invalidate();
                }
                break;
            }
            case '\\':
                switch(auto escaped = input.take()) {
                    case 'n': fits = lines(1); break;
                    case 't': fits = append('\t'); break;
                    case 'w': fits = append(' '); break;
                    case 'i': case 'r':
                        fits = flush();
                        if(fits) m_indent = escaped == 'i' ? m_x : 0;
                        break;
                    case 'k': case 'x': break;
                    default: fits = append(escaped); break;
                }
                break;
            case '[':
                std::tie(m_ruby.text, m_ruby.remaining) = input.ruby();
                break;
            case '#': m_state.chColor = input.color(); break;
            case '&': case '$': input.field(); break;
            default: fits = append(ch); break;
        }
    }
    m_renderDelay = std::max(m_renderDelay, track.finish(all));
    return !m_renderOver;
}

void TextRenderBase::newline() {
    if(flush() && m_characters.size() > lineStart()) breakLine();
}

void TextRenderBase::done() {
    // A pending ruby group alone stays open for the next render.
    newline();
    applyAlignment();
    updateBounds();
    msvcSort(m_characters.begin(), m_characters.end(),
             [](CharacterInfo const &a, CharacterInfo const &b) {
                 return a.delay < b.delay;
             });
}

void TextRenderBase::setRenderSize(int width, int height) {
    m_boxWidth = width;
    m_boxHeight = height;
    clear();
}

void TextRenderBase::clear() {
    m_state = m_default;
    m_ruby = {};
    m_renderOver = false;
    m_renderDelay = 0;
    m_renderText = ttstr();
    m_characters.clear();
    m_buffer.clear();
    m_lines.clear();
    m_alignedLines = 0;
    m_x = m_y = m_indent = 0;
    m_left = m_top = m_right = m_bottom = m_shiftY = 0;
}

void TextRenderBase::setDefault(tTJSVariant settings) {
    m_default.deserialize(settings);
    // A direct defaultFontSize assignment does not change %B or %S.
    m_presetSize = m_default.fontSize;
}

void TextRenderBase::setOption(tTJSVariant options) {
    m_options.deserialize(options);
}

tTJSVariant TextRenderBase::getCharacters(int start, int requested) {
    auto array = TJSCreateArrayObject();
    tTJSVariant result(array, array);
    array->Release();
    size_t const first = static_cast<size_t>(std::max(start, 0));
    size_t const available = first < m_characters.size() ? m_characters.size() - first : 0;
    size_t const count = requested > 0 ? std::min(available, static_cast<size_t>(requested)) : available;
    for(size_t i = 0; i < count; ++i) {
        auto ch = m_characters[first + i].serialize();
        array->PropSetByNum(TJS_MEMBERENSURE, i, &ch, array);
    }
    return result;
}

tTJSVariant TextRenderBase::getKeyWait() {
    iTJSDispatch2 *dsp = TJSCreateArrayObject();
    tTJSVariant ret(dsp, dsp);
    dsp->Release();
    return ret;
}

int TextRenderBase::calcShowCount(double elapsed) {
    for(size_t i = m_characters.size(); i > 0; --i) {
        if(elapsed >= m_characters[i - 1].delay * m_timeScale) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

// register the class
NCB_REGISTER_CLASS(TextRenderBase) {
    Constructor();

    NCB_METHOD(render);
    NCB_METHOD(setRenderSize);
    NCB_METHOD(setDefault);
    NCB_METHOD(setOption);
    NCB_METHOD(getCharacters);
    NCB_METHOD(clear);
    NCB_METHOD(done);
    NCB_METHOD(newline);
    NCB_METHOD(calcLineOffset);
    NCB_PROPERTY_RO(renderLines, get_renderLines);
    NCB_PROPERTY_RO(maxScrollLine, get_maxScrollLine);
    NCB_PROPERTY_RO(maxScrollOffset, get_maxScrollOffset);

    NCB_METHOD(resetFont);
    NCB_METHOD(resetStyle);
    NCB_METHOD(getKeyWait);
    NCB_METHOD(calcShowCount);
    Property(TJS_W("keyWait"), &Class::getKeyWait, &Class::setKeyWait);
    property_delegate(renderCount);
    property_delegate(renderOver);
    property_delegate(renderDelay);
    property_delegate(timeScale);
    property_delegate(renderText);
    property_delegate(renderLeft);
    property_delegate(renderRight);
    property_delegate(renderTop);
    property_delegate(renderBottom);

    property_delegate(vertical);
    property_delegate(bold);
    property_delegate(italic);
    property_delegate(face);
    property_delegate(fontSize);
    property_delegate(fontScale);
    property_delegate(chColor);
    property_delegate(rubySize);
    property_delegate(rubyOffset);
    property_delegate(shadow);
    property_delegate(edge);
    property_delegate(lineSpacing);
    property_delegate(pitch);
    property_delegate(lineSize);
    property_delegate(align);

    property_delegate(defaultBold);
    property_delegate(defaultItalic);
    property_delegate(defaultFace);
    property_delegate(defaultFontSize);
    property_delegate(defaultFontScale);
    property_delegate(defaultChColor);
    property_delegate(defaultRubySize);
    property_delegate(defaultRubyOffset);
    property_delegate(defaultShadow);
    property_delegate(defaultEdge);
    property_delegate(defaultLineSpacing);
    property_delegate(defaultPitch);
    property_delegate(defaultLineSize);
    property_delegate(defaultAlign);
    property_delegate(defaultValign);
};
