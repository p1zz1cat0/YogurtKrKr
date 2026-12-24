#pragma once

using RgbColor = uint32_t;

template<typename T>
static void readSetting(iTJSDispatch2 *dict, const tjs_char *key, T &out) {
    tTJSVariant value;
    if(TJS_FAILED(dict->PropGet(0, key, nullptr, &value, dict)) || value.Type() == tvtVoid)
        return;
    if constexpr(std::is_same_v<T, ttstr>) {
        if(auto str = value.AsStringNoAddRef()) out = ttstr(str);
    } else if constexpr(std::is_same_v<T, double>) {
        out = static_cast<double>(value);
    } else {
        out = static_cast<tjs_int>(value);
    }
}

static void writeField(iTJSDispatch2 *dict, const tjs_char *key, tTJSVariant value) {
    dict->PropSet(TJS_MEMBERENSURE, key, nullptr, &value, dict);
}

struct TextRenderState {
    bool bold = false;
    bool italic = false;
    ttstr face = TJS_W("user");
    int fontSize = 24;
    double fontScale = 1.0;
    RgbColor chColor = 0xffffff;
    int rubySize = 10;
    int rubyOffset = -2;
    bool shadow = true;
    RgbColor shadowColor = 0x000000;
    bool edge = false;
    RgbColor edgeColor = 0x0080ff;
    int lineSpacing = 6;
    int pitch = 0;
    int lineSize = 0;
    int align = -1;  // -1 left, 0 center, 1 right
    int valign = -1; // -1 top, 0 center, 1 bottom

    void deserialize(tTJSVariant t) {
        auto dict = t.AsObjectNoAddRef();
        if(!dict) {
            return;
        }

        readSetting(dict, TJS_W("bold"), bold);
        readSetting(dict, TJS_W("italic"), italic);
        readSetting(dict, TJS_W("fontSize"), fontSize);
        readSetting(dict, TJS_W("fontScale"), fontScale);
        readSetting(dict, TJS_W("face"), face);
        readSetting(dict, TJS_W("chColor"), chColor);
        readSetting(dict, TJS_W("rubySize"), rubySize);
        readSetting(dict, TJS_W("rubyOffset"), rubyOffset);
        readSetting(dict, TJS_W("shadow"), shadow);
        readSetting(dict, TJS_W("shadowColor"), shadowColor);
        readSetting(dict, TJS_W("edge"), edge);
        readSetting(dict, TJS_W("edgeColor"), edgeColor);
        readSetting(dict, TJS_W("lineSpacing"), lineSpacing);
        readSetting(dict, TJS_W("pitch"), pitch);
        readSetting(dict, TJS_W("lineSize"), lineSize);
        readSetting(dict, TJS_W("align"), align);
        readSetting(dict, TJS_W("valign"), valign);

        // The original TextRender.dll reads lowercase keys. Games call
        // setDefault(%["fontsize" => ..., "align" => 0, ...]), for example
        // the RIDDLE JOKER choice buttons. Read them after the camelCase
        // keys, so that the original spelling wins.
        readSetting(dict, TJS_W("fontsize"), fontSize);
        readSetting(dict, TJS_W("color"), chColor);
        readSetting(dict, TJS_W("rubysize"), rubySize);
        readSetting(dict, TJS_W("rubyoffset"), rubyOffset);
        readSetting(dict, TJS_W("shadowcolor"), shadowColor);
        readSetting(dict, TJS_W("edgecolor"), edgeColor);
        readSetting(dict, TJS_W("linespacing"), lineSpacing);
        readSetting(dict, TJS_W("linesize"), lineSize);
    }
};

struct TextRenderOptions {
    bool ignoreDelay = false;
    bool widthTimeScale = false;
    bool ignoreOverY = false; // keep lines below the box (ignore_over/ignore_overy)
    bool ignoreXr = false;    // ignore %n
    // Auto-indent brackets. A close pairs with the open at the same index.
    ttstr begin = TJS_W("「『（‘“〔［｛〈《");
    ttstr end = TJS_W("」』）’”〕］｝〉》");

    void deserialize(tTJSVariant t) {
        auto dict = t.AsObjectNoAddRef();
        if(!dict) {
            return;
        }

        // The original replaces the whole set for each key.
        readSetting(dict, TJS_W("begin"), begin);
        readSetting(dict, TJS_W("end"), end);
        readSetting(dict, TJS_W("ignore_delay"), ignoreDelay);
        readSetting(dict, TJS_W("width_time_scale"), widthTimeScale);
        readSetting(dict, TJS_W("ignore_over"), ignoreOverY);
        readSetting(dict, TJS_W("ignore_overy"), ignoreOverY);
        readSetting(dict, TJS_W("ignore_xr"), ignoreXr);
    }
};

struct RubyInfo {
    ttstr text;
    double x = 0;
    double y = 0;
    int size = 0;

    tTJSVariant serialize() const {
        auto dict = TJSCreateDictionaryObject();
        tTJSVariant result(dict, dict);
        dict->Release();
        writeField(dict, TJS_W("text"), text);
        writeField(dict, TJS_W("x"), x);
        writeField(dict, TJS_W("y"), y);
        writeField(dict, TJS_W("size"), size);
        return result;
    }
};

struct CharacterInfo {
    bool bold = false;
    bool italic = false;
    bool graph = false;
    bool vertical = false;
    ttstr face = TJS_W("user");

    int x = 0;
    int y = 0;
    int cw = 0;
    int size = 0;

    RgbColor color = 0xffffff;
    RgbColor edge = 0;
    RgbColor shadow = 0;

    ttstr text = TJS_W("");

    int align = -1; // layout only; not given to the script

    double delay = 0;
    std::vector<RubyInfo> ruby;
    bool rubyArray = false;

    // Auto-indent actions. flush() does them when it places the character,
    // because the indent is the cursor after the character.
    bool hang = false;        // move back by cw before placing
    bool setIndent = false;   // indent = cursor after this character
    bool resetIndent = false; // indent = 0

    tTJSVariant serialize() const {
        auto dict = TJSCreateDictionaryObject();
        tTJSVariant result(dict, dict);
        dict->Release();

        writeField(dict, TJS_W("bold"), bold);
        writeField(dict, TJS_W("italic"), italic);
        writeField(dict, TJS_W("graph"), graph);
        writeField(dict, TJS_W("vertical"), vertical);
        writeField(dict, TJS_W("x"), x);
        writeField(dict, TJS_W("y"), y);
        writeField(dict, TJS_W("cw"), cw);
        writeField(dict, TJS_W("size"), size);
        writeField(dict, TJS_W("face"), face);

        writeField(dict, TJS_W("color"), static_cast<tjs_int>(color));
        writeField(dict, TJS_W("edge"), edge ? tTJSVariant(static_cast<tjs_int>(edge)) : tTJSVariant());
        writeField(dict, TJS_W("shadow"), shadow ? tTJSVariant(static_cast<tjs_int>(shadow)) : tTJSVariant());

        writeField(dict, TJS_W("text"), text);
        writeField(dict, TJS_W("delay"), delay);
        if(!ruby.empty()) {
            tTJSVariant value;
            if(rubyArray) {
                auto array = TJSCreateArrayObject();
                value = tTJSVariant(array, array);
                array->Release();
                for(size_t i = 0; i < ruby.size(); ++i) {
                    auto item = ruby[i].serialize();
                    array->PropSetByNum(TJS_MEMBERENSURE, i, &item, array);
                }
            } else {
                value = ruby.front().serialize();
            }
            dict->PropSet(TJS_MEMBERENSURE, TJS_W("ruby"), nullptr, &value, dict);
        }

        return result;
    }
};
