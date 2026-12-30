#include "platform.h"
#include "tool_util.h"

int main(int argc, char **argv) {
    return tool_pwd(argc, argv, platform_getenv("PWD"));
}
