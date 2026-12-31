#pragma once

#include <string>
#include <vector>

class Scene;

// Charon Rocky（アセットの生成・設計・配置。別のプログラム、別のポート）との接続。
// 口の仕様は docs/dev/rocky-link.md。どれも HTTP のスレッドから呼ぶ。
namespace wizengine {
namespace rockylink {

// GET <prefix>/link: この Core の素性と、いま配置を受けられるか（JSON）。
std::string linkJson(Scene& scene, bool editorPage);

// GET <prefix>/rocky: config.json の rocky.url の Rocky が動いているか（JSON）。
// 相手へ 1 回つなぐ（つながらなければ 1 秒ほどで諦める）。
std::string rockyStatusJson(const std::string& url);

// POST <prefix>/append: 本文 = 足す物だけのシーン文書（XML）、ifMatch = 見ていた
// /scene.xml の ETag。物理スレッドが適用し終えるまで待ち、結果を返す（JSON）。
// replace（?replace=<名前>、繰り返せる）があれば、足さずに、その名前の仮の箱の形を替える。
std::string append(Scene& scene, bool editorPage, const std::string& ifMatch,
                   const std::vector<std::string>& replace, const std::string& xml, int& status);

}  // namespace rockylink
}  // namespace wizengine
