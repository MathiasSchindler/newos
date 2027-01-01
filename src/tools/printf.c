#include "tool_printf.h"

int main(int argc, char **argv) {
    static ToolOutputBuffer output;
    return tool_printf(1, argc, argv, &output);
}
