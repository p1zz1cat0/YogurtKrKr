//
// Shared random number generator for a Motion Player hierarchy.
//
#pragma once

#include <ctime>
#include <memory>
#include <optional>

#include "ScriptMgnIntf.h"
#include "tjs.h"
#include "tjsMT19937ar-cok.h"
#include "tjsRandomGenerator.h"

namespace motion::detail {

    // Shared random generator owned by a root Player and inherited by all
    // child motion and particle Players. Uses TJS::tTJSMersenneTwister
    // directly when global.Math.RandomGenerator is the built-in native class,
    // and falls back to a script object instance when script replaces it.
    class MotionRandom {
    public:
        MotionRandom(const MotionRandom &) = delete;
        MotionRandom &operator=(const MotionRandom &) = delete;
        MotionRandom(MotionRandom &&) = delete;
        MotionRandom &operator=(MotionRandom &&) = delete;

        // Create a generator for a root Player. Inspects
        // global.Math.RandomGenerator once to select the native or script path.
        static std::shared_ptr<MotionRandom> createForRoot() {
            std::shared_ptr<MotionRandom> instance(new MotionRandom());
            if(tTJSVariant scriptGenerator;
               tryCreateScriptGenerator(scriptGenerator)) {
                instance->_scriptGenerator = std::move(scriptGenerator);
                return instance;
            }
            instance->initNativeDefault();
            return instance;
        }

        // Create a deterministic native generator with an explicit seed.
        static std::shared_ptr<MotionRandom> createNative(unsigned long seed) {
            std::shared_ptr<MotionRandom> instance(new MotionRandom());
            instance->_native.emplace(seed);
            return instance;
        }

        // Return a random double in [0.0, 1.0).
        double nextDouble() {
            if(_native.has_value()) {
                return _native->rand_double();
            }
            if(_scriptGenerator.Type() == tvtObject) {
                if(iTJSDispatch2 *obj = _scriptGenerator.AsObjectNoAddRef()) {
                    tTJSVariant result;
                    static tjs_uint32 hint = 0;
                    const tjs_error hr = obj->FuncCall(
                        0, TJS_W("random"), &hint, &result, 0, nullptr, obj);
                    if(TJS_SUCCEEDED(hr)) {
                        return static_cast<double>(result);
                    }
                }
            }
            return 0.0;
        }

        [[nodiscard]] bool isNative() const { return _native.has_value(); }

        [[nodiscard]] bool isScript() const {
            return !_native.has_value() &&
                _scriptGenerator.Type() == tvtObject &&
                _scriptGenerator.AsObjectNoAddRef() != nullptr;
        }

    private:
        MotionRandom() = default;

        // Seed the native Mersenne Twister using the same entropy source as
        // TJS::tTJSNI_RandomGenerator::Randomize.
        void initNativeDefault() {
            if(TJS::TJSGetRandomBits128 != nullptr) {
                tjs_uint8 buf[32]{};
                unsigned long seedWords[32]{};
                TJS::TJSGetRandomBits128(buf);
                TJS::TJSGetRandomBits128(buf + 16);
                for(int i = 0; i < 32; ++i) {
                    seedWords[i] = static_cast<unsigned long>(buf[i]) +
                        (static_cast<unsigned long>(buf[i]) << 8) +
                        (static_cast<unsigned long>(buf[1]) << 16) +
                        (static_cast<unsigned long>(buf[i]) << 24);
                }
                _native.emplace(seedWords, 32UL);
            } else {
                _native.emplace(
                    static_cast<unsigned long>(std::time(nullptr)));
            }
        }

        // Check global.Math.RandomGenerator. If script replaced the built-in
        // native class, construct one script instance and return true.
        static bool tryCreateScriptGenerator(tTJSVariant &outGenerator) {
            tTJS *engine = TVPGetScriptEngine();
            if(!engine) {
                return false;
            }
            iTJSDispatch2 *global = engine->GetGlobalNoAddRef();
            if(!global) {
                return false;
            }

            try {
                tTJSVariant mathVal;
                if(TJS_FAILED(global->PropGet(TJS_MEMBERMUSTEXIST,
                                              TJS_W("Math"), nullptr, &mathVal,
                                              global)) ||
                   mathVal.Type() != tvtObject) {
                    return false;
                }
                iTJSDispatch2 *mathObj = mathVal.AsObjectNoAddRef();
                if(!mathObj) {
                    return false;
                }

                tTJSVariant rgClassVal;
                if(TJS_FAILED(mathObj->PropGet(TJS_MEMBERMUSTEXIST,
                                               TJS_W("RandomGenerator"),
                                               nullptr, &rgClassVal,
                                               mathObj)) ||
                   rgClassVal.Type() != tvtObject) {
                    return false;
                }
                iTJSDispatch2 *rgClassObj = rgClassVal.AsObjectNoAddRef();
                if(!rgClassObj) {
                    return false;
                }

                // Use the native Mersenne Twister directly when the built-in
                // RandomGenerator class is unchanged.
                if(dynamic_cast<const TJS::tTJSNC_RandomGenerator *>(
                       rgClassObj) != nullptr) {
                    return false;
                }

                iTJSDispatch2 *created = nullptr;
                const tjs_error hr = rgClassObj->CreateNew(
                    0, nullptr, nullptr, &created, 0, nullptr, rgClassObj);
                if(TJS_SUCCEEDED(hr) && created != nullptr) {
                    outGenerator = tTJSVariant(created, created);
                    created->Release();
                    return true;
                }
            } catch(...) {
                return false;
            }

            return false;
        }

        // Constructed in place; MotionRandom is non-movable so the internal
        // state pointer of tTJSMersenneTwister stays valid.
        std::optional<TJS::tTJSMersenneTwister> _native;
        tTJSVariant _scriptGenerator;
    };

} // namespace motion::detail
