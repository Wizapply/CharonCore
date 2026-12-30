#pragma once

#include "app/AppConfig.h"

class Scene;

namespace wizengine {

// 本体だけが登録する。共有メモリを作れなかった場合は shmName を空にする。
void installEventCommands(Scene& scene, const EventCommands& commands, const std::string& shmName);
std::vector<std::string> eventCommandNames(const EventCommands& commands, const std::string& scene);

}  // namespace wizengine
