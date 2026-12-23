int test_input(void);
int test_menu(void);
int test_strip(void);

int main(void)
{
    return test_input() || test_menu() || test_strip();
}
