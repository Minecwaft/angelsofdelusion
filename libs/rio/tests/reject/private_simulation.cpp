// expect-error: 'simulate' is not a member of 'rio::wasapi'
import rio.windows;
int main() { (void)&rio::wasapi::simulate; }
