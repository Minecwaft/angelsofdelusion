import miyu.modes;
import mojo.draw_mode;
int main(int argc, char **argv) {
    return miyu::write_modes<mojo::render::draw_mode>(argc, argv);
}
