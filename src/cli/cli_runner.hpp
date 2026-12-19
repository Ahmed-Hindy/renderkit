#pragma once

#include <QString>

namespace rk {
struct CliDispatchResult {
    bool launch_gui = false;
    QString initial_path;
    QString initial_preset;
    int exit_code = 0;
};

bool should_launch_gui_for_args(int argc, char **argv);
CliDispatchResult dispatch_cli(int argc, char **argv);
} // namespace rk
