/* Retain a distinct image for each first-execution measurement. */
static const volatile char build_id[] = PROBE_ID;

int main(void) {
    return build_id[0] == '\0';
}
