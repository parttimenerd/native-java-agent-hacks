#include <cstdint>

struct HPFixtureBase {
    virtual ~HPFixtureBase() = default;
    virtual int value();
};

int HPFixtureBase::value() {
    volatile int seed = 7;
    volatile int delta = 4;
    return seed + delta;
}

extern "C" HPFixtureBase* hp_vtable_fixture_create() {
    return new HPFixtureBase();
}

extern "C" void hp_vtable_fixture_destroy(HPFixtureBase* obj) {
    delete obj;
}

extern "C" int hp_vtable_fixture_value(HPFixtureBase* obj) {
    return obj ? obj->value() : -1;
}