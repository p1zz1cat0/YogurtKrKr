#pragma once

// Each render starts a new track. A sync point can include unplaced glyphs.
class Timeline {
    std::vector<CharacterInfo> &placed;
    std::vector<CharacterInfo> &pending;
    size_t anchor;
    double anchorTime = 0;
    double delay = 0;
    double last = 0;
    double base;
    double step;
    bool hasGlyphs = false;

public:
    Timeline(std::vector<CharacterInfo> &placed, std::vector<CharacterInfo> &pending,
             int diff, int all)
        : placed(placed), pending(pending), anchor(placed.size()),
          base(std::max(diff, 0)), step(all > 0 && base == 0 ? 1 : base) {}

    double advance(double widthScale) {
        hasGlyphs = true;
        last = delay;
        delay += step * widthScale;
        return last;
    }

    void command(tjs_char code, int value, bool empty) {
        double amount = std::max(value, 0);
        switch(code) {
            case 'd': step = base * (empty ? 100 : amount) / 100; break;
            case 'a': step = empty ? base : amount; break;
            case 'w': delay += base * amount / 100; break;
            case 't': delay += amount; break;
            case 'D': {
                double target = std::max(amount, anchorTime);
                if(target < delay)
                    scale((target - anchorTime) / (delay - anchorTime));
                delay = anchorTime = target;
                anchor = placed.size() + pending.size();
                break;
            }
        }
    }

    double finish(int all) {
        if(!hasGlyphs) return 0;
        double span = last + (base > 0 ? base : 1) - anchorTime;
        if(all > anchorTime && span > 0) {
            scale((all - anchorTime) / span);
            return all;
        }
        return last + base;
    }

private:
    void scale(double factor) {
        auto retime = [&](double &t) { t = anchorTime + (t - anchorTime) * factor; };
        for(size_t i = anchor; i < placed.size(); ++i) retime(placed[i].delay);
        for(size_t i = std::max(anchor, placed.size()) - placed.size(); i < pending.size(); ++i)
            retime(pending[i].delay);
        retime(last);
    }
};
