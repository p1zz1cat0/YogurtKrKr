#pragma once

// The rasterizer is shared. Bind on the first miss of each render and
// invalidate advances when a format code changes the face or style.
class Glyphs {
    struct Entry {
        int size = -1;
        tjs_char ch = 0;
        int width = 0;
    };
    std::array<Entry, 256> cache{};
    int activeSize = -1;
    const TextRenderState &style;

public:
    explicit Glyphs(const TextRenderState &style) : style(style) {}

    void invalidate() {
        cache.fill({});
        activeSize = -1;
    }

    CharacterInfo glyph(tjs_char ch) {
        return {.bold = style.bold, .italic = style.italic, .face = style.face,
                .cw = width(ch, style.fontSize), .size = style.fontSize,
                .color = style.chColor, .edge = style.edge ? style.edgeColor : 0,
                .shadow = style.shadow ? style.shadowColor : 0,
                .text = ttstr() + ch, .align = style.align};
    }

    std::vector<CharacterInfo> group(const ttstr &text, const ttstr &ruby) {
        auto count = text.GetLen();
        auto rubyCount = ruby.GetLen();
        auto const bases = pluginSafety::checkedElementBytes(static_cast<size_t>(count),
            sizeof(CharacterInfo));
        auto const accents = pluginSafety::checkedElementBytes(static_cast<size_t>(rubyCount),
            sizeof(RubyInfo) + sizeof(double));
        pluginSafety::OperationBudget budget;
        if(!bases || !accents ||
           !pluginSafety::validateAllocationBudget(bases.value, budget) ||
           !pluginSafety::validateAllocationBudget(accents.value, budget)) {
            TVPThrowExceptionMessage(TJS_W("TextRender: ruby group too large"));
        }
        std::vector<CharacterInfo> basesInfo;
        basesInfo.reserve(count);
        double span = double(style.pitch) * (count - 1);
        for(tjs_int i = 0; i < count; ++i) {
            auto &base = basesInfo.emplace_back(glyph(text[i]));
            base.rubyArray = count > 1;
            span += base.cw;
        }
        if(!rubyCount) return basesInfo;

        std::vector<double> widths;
        widths.reserve(rubyCount);
        double rubySpan = 0;
        for(tjs_int i = 0; i < rubyCount; ++i)
            rubySpan += widths.emplace_back(width(ruby[i], style.rubySize));

        double y = -double(style.rubySize) - style.rubyOffset;
        if(count == 1) {
            basesInfo.front().ruby.push_back({ruby, (span - rubySpan) / 2, y, style.rubySize});
            return basesInfo;
        }

        // Distribute centers over the wider span. Offsets are relative
        // to the owning base, even when layout later wraps the group.
        double first = basesInfo.front().cw;
        span -= (first + basesInfo.back().cw) / 2;
        rubySpan -= (widths.front() + widths.back()) / 2;
        double x = first / 2 - std::max(0.0, rubySpan - span) / 2;
        double step = rubyCount > 1 ? std::max(span, rubySpan) / (rubyCount - 1) : 0;
        size_t target = 0;
        for(tjs_int i = 0; i < rubyCount; ++i) {
            auto &base = basesInfo[target];
            base.ruby.push_back({ttstr() + ruby[i], x - widths[i] / 2, y, style.rubySize});
            x += step;
            double advance = double(base.cw) + style.pitch;
            if(target + 1 < basesInfo.size() && x > advance) {
                ++target;
                x -= advance;
            }
        }
        return basesInfo;
    }

private:
    int width(tjs_char ch, int size) {
        // FreeType stores pixels per EM in an unsigned short.
        if(!std::in_range<uint16_t>(size))
            TVPThrowExceptionMessage(TJS_W("TextRender: invalid font size"));
        auto &entry = cache[(unsigned(ch) + unsigned(size) * 31) % cache.size()];
        if(entry.size == size && entry.ch == ch) return entry.width;

        auto rasterizer = GetCurrentRasterizer();
        if(activeSize != size) {
            auto flags = (style.bold ? TVP_TF_BOLD : 0) | (style.italic ? TVP_TF_ITALIC : 0);
            rasterizer->ApplyFont(tTVPFont{size, static_cast<tjs_uint32>(flags), 0, style.face});
            activeSize = size;
        }
        int advance = 0, height = 0;
        rasterizer->GetTextExtent(ch, advance, height);
        entry = {size, ch, advance};
        return advance;
    }
};
