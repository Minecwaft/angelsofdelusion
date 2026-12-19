// expect-error: hoshino: duplicate setting id for
import hoshino.settings;

struct collision { unsigned fmilvwpu, fwzpxqzl; };
static_assert(hoshino::setting_id("fmilvwpu")==hoshino::setting_id("fwzpxqzl"));
int main() { return int(hoshino::settings<collision,1>::bytes); }
