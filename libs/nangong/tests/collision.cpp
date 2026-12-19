// expect-error: duplicate setting id
import std;
import hoshino.settings;
struct Conflicting { unsigned fb4252ba3ae98, f397eabd78617; };
static_assert(hoshino::settings<Conflicting,1>::bytes > 0);
