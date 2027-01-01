#include "tool_echo.h"

int main(int argc, char **argv) {
    static ToolOutputBuffer output;
    return tool_echo(1, argc, argv, &output);
}
