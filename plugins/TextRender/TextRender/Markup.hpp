#pragma once

class Markup {
    using View = std::basic_string_view<tjs_char>;
    View input;

public:
    explicit Markup(const ttstr &text) : input(text.c_str(), text.GetLen()) {}
    bool empty() const { return input.empty(); }

    tjs_char take() {
        if(empty()) TVPThrowExceptionMessage(TJS_W("TextRender: unexpected EOF"));
        auto ch = input.front();
        input.remove_prefix(1);
        return ch;
    }

    bool flag() {
        auto ch = take();
        if(ch != '0' && ch != '1')
            TVPThrowExceptionMessage(TJS_W("TextRender: expected 0 or 1"));
        return ch == '1';
    }

    View field(tjs_char delimiter = ';') {
        auto end = input.find(delimiter);
        if(end == View::npos)
            TVPThrowExceptionMessage(TJS_W("TextRender: missing delimiter"));
        auto value = input.substr(0, end);
        input.remove_prefix(end + 1);
        return value;
    }

    static int number(View digits, int value = 0) {
        bool negative = digits.starts_with('-');
        if(negative) digits.remove_prefix(1);
        for(auto ch : digits) {
            if(ch < '0' || ch > '9' ||
               value > (std::numeric_limits<int>::max() - (ch - '0')) / 10)
                TVPThrowExceptionMessage(TJS_W("TextRender: invalid integer"));
            value = value * 10 + (ch - '0');
        }
        return negative ? -value : value;
    }

    // Both the count and delimiter are optional. Keep the next glyph.
    int lineBreaks() {
        size_t n = input.starts_with('-') ? 1 : 0;
        while(n < input.size() && input[n] >= '0' && input[n] <= '9') ++n;
        int count = n ? number(input.substr(0, n)) : 1;
        input.remove_prefix(n);
        if(input.starts_with(';')) input.remove_prefix(1);
        return count;
    }

    std::pair<ttstr, int> ruby() {
        auto value = field(']');
        auto comma = value.find(',');
        if(comma == View::npos) return {ttstr(value.data(), value.size()), 0};
        auto digits = value.substr(comma + 1);
        if(digits.starts_with('-'))
            TVPThrowExceptionMessage(TJS_W("TextRender: invalid ruby count"));
        return {ttstr(value.data(), comma), number(digits)};
    }

    RgbColor color() {
        auto digits = field();
        if(digits.empty()) return 0xffffff;
        RgbColor value = 0;
        for(auto ch : digits) {
            value <<= 4;
            if(ch >= '0' && ch <= '9') value |= ch - '0';
            else if(ch >= 'a' && ch <= 'f') value |= ch - 'a' + 10;
            else if(ch >= 'A' && ch <= 'F') value |= ch - 'A' + 10;
            else TVPThrowExceptionMessage(TJS_W("TextRender: invalid color"));
        }
        return value;
    }

    void style(tjs_char code, TextRenderState &state,
               const TextRenderState &defaults, int presetSize) {
        switch(code) {
            case ';': state.fontSize = defaults.fontSize; break;
            case 'f': {
                auto face = field();
                state.face = ttstr(face.data(), face.size());
                break;
            }
            case 'b': state.bold = flag(); break;
            case 'i': state.italic = flag(); break;
            case 's': state.shadow = flag(); break;
            case 'e': state.edge = flag(); break;
            case 'C': state.align = 0; break;
            case 'R': state.align = 1; break;
            case 'L': state.align = -1; break;
            case 'p': state.pitch = number(field()); break;
            case 'l': field(); break;
            case 'S': state.fontSize = presetSize / 2; break;
            case 'B':
                if(!std::in_range<int>(int64_t(presetSize) * 2))
                    TVPThrowExceptionMessage(TJS_W("TextRender: invalid font size"));
                state.fontSize = presetSize * 2;
                break;
            default: {
                if(code < '0' || code > '9')
                    TVPThrowExceptionMessage(TJS_W("TextRender: unknown format code"));
                auto percent = number(field(), code - '0');
                auto size = int64_t(defaults.fontSize) * percent / 100;
                if(size < 0 || size > std::numeric_limits<int>::max())
                    TVPThrowExceptionMessage(TJS_W("TextRender: invalid font size"));
                state.fontSize = static_cast<int>(size);
            }
        }
    }
};
