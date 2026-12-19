import mojo_tests.stage;
import mojo_tests.saves;
import mojo_tests.audio;
import mojo_tests.assets;
import mojo_tests.disc;
import mojo_tests.input;
import mojo_tests.integration;
#ifdef MOJO_RENDER
import mojo_tests.menus;
import mojo_tests.pack;
#endif
import madi;

consteval { madi::build_runner(); }
