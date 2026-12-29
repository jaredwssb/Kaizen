int test_sd_bus(void);
int test_views(void);
int test_media(void);
int test_dng(void);
int test_photo(void);
int test_meter(void);
int test_balance(void);
int test_write(void);
int test_repair(void);
int test_shutter(void);
int test_input(void);
int test_menu(void);
int test_lens(void);
int test_strip(void);

int main(void)
{
    return test_sd_bus() || test_input() || test_menu() || test_strip() || test_views() || test_media() || test_dng() || test_photo() || test_meter() || test_balance() || test_write() || test_repair() || test_shutter() || test_lens();
}
