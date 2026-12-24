#pragma once

static int coordinate(int64_t value) {
    if(!std::in_range<int>(value))
        TVPThrowExceptionMessage(TJS_W("TextRender: coordinate overflow"));
    return static_cast<int>(value);
}

static bool keepWithNext(const CharacterInfo &info) {
    constexpr std::basic_string_view<tjs_char> leading = TJS_W("\\$([{?‘“（〔［｛〈《「『【￥＄￡");
    return leading.contains(info.text[0]);
}

struct AutoIndent {
    int mode;
    bool first = true;
    bool lineStart = true;
    int depth = 0;
    tjs_char opener = 0;

    void mark(CharacterInfo &info, const TextRenderOptions &options) {
        if(!mode) return;
        auto ch = info.text[0];
        auto open = options.begin.c_str();
        using View = std::basic_string_view<tjs_char>;
        if(View(open).contains(ch)) {
            info.hang = mode < 0 && first;
            if(lineStart && depth == 0) {
                info.setIndent = true;
                opener = ch;
            }
            ++depth;
        } else if(auto close = View(options.end.c_str()).find(ch); close != View::npos) {
            info.resetIndent = depth == 1 && opener && View(open).find(opener) == close;
            --depth;
        }
        first = lineStart = false;
    }
};

// Close the open line (textrender.dll 0x10011300). If the line goes below
// the box, set renderOver. Without ignore_over, drop the glyphs of the line,
// keep the pending ruby and stop render(). Else record the line, move the
// pen to the next line and drop the pending ruby group.
bool TextRenderBase::breakLine() {
    int thickness = m_state.fontSize;
    for(size_t i = lineStart(); i < m_characters.size(); ++i) {
        thickness = std::max(thickness, m_characters[i].size);
    }
    if(m_boxHeight > 0 && m_boxHeight < int64_t(m_y) + thickness) {
        m_renderOver = true;
        if(!m_options.ignoreOverY) {
            m_characters.resize(lineStart());
            m_x = m_indent;
            return false;
        }
    }
    if(m_lines.size() >= pluginSafety::kDefaultSingleAllocationLimit / sizeof(LineInfo))
        TVPThrowExceptionMessage(TJS_W("TextRender: too many lines"));
    auto next = coordinate(int64_t(m_y) + thickness + m_state.lineSpacing);
    m_lines.push_back({m_y, thickness, m_characters.size()});
    m_x = m_indent;
    m_y = next;
    m_ruby = {};
    return true;
}

// Return the offset of a line. Out of range gives renderBottom.
int TextRenderBase::calcLineOffset(int index) {
    // textrender.dll terminates the process here (0xC0000417).
    if(index < 0) {
        TVPThrowExceptionMessage(TJS_W("TextRender: negative line index"));
    }
    // ponytail: horizontal only; the dll gives the box width for vertical
    // text, add it when vertical layout exists.
    return static_cast<size_t>(index) < m_lines.size() ? 0 : m_bottom;
}

// The first line to show so that the last lines fill the box.
int TextRenderBase::get_maxScrollLine() const {
    int64_t rest = m_boxHeight;
    for(size_t i = m_lines.size(); i > 0; --i) {
        int const thickness = m_lines[i - 1].thickness;
        if(rest <= thickness) {
            return i == m_lines.size() ? 0 : static_cast<int>(i);
        }
        rest -= thickness;
    }
    return 0;
}

void TextRenderBase::commit(size_t first, size_t last) {
    for(size_t i = first; i < last; ++i) {
        m_renderText += m_buffer[i].text;
        m_characters.push_back(std::move(m_buffer[i]));
    }
}

bool TextRenderBase::flush(bool force) {
    if(m_buffer.empty()) {
        return true;
    }

    auto x = m_x;
    // Keep indent changes local until the characters are placed. A retry
    // (flush(true) below) must start the new line at the old indent.
    auto indent = m_indent;
    size_t placed = 0; // m_buffer before this index is committed

    for(size_t k = 0; k < m_buffer.size(); ++k) {
        auto &ch = m_buffer[k];
        auto advance_width = ch.cw;
        if(ch.hang) {
            x = coordinate(int64_t(x) - advance_width);
        }
        auto new_x = coordinate(int64_t(advance_width) + x + m_state.pitch);

        // Retry the whole run once. Split only if it cannot fit on a
        // fresh line. Accept one oversized glyph on an empty line.
        bool occupied = lineStart() < m_characters.size();
        if(new_x > m_boxWidth && (k > placed || occupied)) {
            bool retry = !force && occupied;
            if(!retry) {
                commit(placed, k);
                placed = k;
                m_indent = indent;
            }
            if(!breakLine()) {
                m_buffer.clear();
                return false;
            }
            if(retry) return flush(true);
            x = m_x;
            new_x = coordinate(int64_t(advance_width) + x + m_state.pitch);
        }

        ch.x = x;
        ch.y = m_y;

        x = new_x;
        if(ch.setIndent) {
            indent = x;
        }
        if(ch.resetIndent) {
            indent = 0;
        }
    }

    commit(placed, m_buffer.size());
    m_x = x;
    m_indent = indent;
    m_buffer.clear();
    return true;
}

void TextRenderBase::applyAlignment() {
    int dy = 0;
    if(m_default.valign != -1 && !m_lines.empty()) {
        auto space = int64_t(m_boxHeight) - m_lines.back().top - m_lines.back().thickness;
        dy = coordinate(m_default.valign == 0 ? space / 2 : space);
    }

    // Delay sorting can interleave old lines. Only their combined
    // prefix is still contiguous. Move it by the change in alignment.
    size_t first = m_alignedLines ? m_lines[m_alignedLines - 1].end : 0;
    if(dy != m_shiftY) {
        for(size_t i = 0; i < first; ++i) {
            auto &ch = m_characters[i];
            ch.y = coordinate(int64_t(ch.y) + dy - m_shiftY);
        }
        m_shiftY = dy;
    }

    for(; m_alignedLines < m_lines.size(); ++m_alignedLines) {
        auto const &line = m_lines[m_alignedLines];
        if(first == line.end) continue;
        int align = m_characters[line.end - 1].align;
        int64_t dx = 0;
        if(align != -1) {
            int64_t right = 0;
            for(size_t i = first; i < line.end; ++i) {
                auto const &ch = m_characters[i];
                right = std::max(right, int64_t(ch.x) + ch.cw);
            }
            dx = (m_boxWidth - right) / (align == 0 ? 2 : 1);
        }
        auto bottom = int64_t(line.top) + line.thickness + dy;
        for(size_t i = first; i < line.end; ++i) {
            auto &ch = m_characters[i];
            ch.x = coordinate(ch.x + dx);
            ch.y = coordinate(bottom - ch.size);
        }
        first = line.end;
    }
}

// Set renderLeft/Top/Right/Bottom. Top and bottom come from the line
// records (line spacing not included), moved by valign like the glyphs.
void TextRenderBase::updateBounds() {
    m_left = m_top = m_right = m_bottom = 0;
    if(m_lines.empty()) {
        return;
    }
    m_top = coordinate(int64_t(m_lines.front().top) + m_shiftY);
    m_bottom = coordinate(int64_t(m_lines.back().top) + m_lines.back().thickness + m_shiftY);
    for(size_t i = 0; i < m_characters.size(); ++i) {
        auto const &ch = m_characters[i];
        m_left = i == 0 ? ch.x : std::min(m_left, ch.x);
        m_right = std::max(m_right, coordinate(int64_t(ch.x) + ch.cw));
    }
}
