#include "../core/parser.hpp"
#include "../core/renamer.hpp"

#include <cassert>
#include <string>

int main() {
  const std::u16string source = u"local v1=game:GetService(\"Players\")\nlocal v2=v1.LocalPlayer\nlocal v3=Instance.new(\"Part\")\nlocal v4={id=v2.UserId}\ngame.PlayerAdded:Connect(function(v5) print(v5.UserId) end)\nfor v6,v7 in ipairs(v1:GetPlayers()) do print(v6,v7) end\nreturn v1,v2,v3,v4";
  auto parsed = prometheus::parse(source);
  const auto renamed = prometheus::rename_generated(source, *parsed.root);
  assert(renamed.renamed_bindings == 7);
  assert(renamed.source.find(u"local players=") != std::u16string::npos);
  assert(renamed.source.find(u"local localPlayer=") != std::u16string::npos);
  assert(renamed.source.find(u"local part=") != std::u16string::npos);
  assert(renamed.source.find(u"local tbl=") != std::u16string::npos);
  assert(renamed.source.find(u"function(player)") != std::u16string::npos);
  assert(renamed.source.find(u"for index,player in") != std::u16string::npos);
  assert(renamed.source.find(u"v1") == std::u16string::npos);
  auto renamed_ast = prometheus::parse(renamed.source);
  assert(renamed_ast.root != nullptr);

  const std::u16string shadow = u"local v1=game:GetService(\"Players\")\ndo local v2=v1.LocalPlayer; print(v2) end\nreturn v1";
  auto shadow_ast = prometheus::parse(shadow);
  const auto shadow_output = prometheus::rename_generated(shadow, *shadow_ast.root);
  assert(shadow_output.source.find(u"local players=") != std::u16string::npos);
  assert(shadow_output.source.find(u"local localPlayer=") != std::u16string::npos);
  assert(shadow_output.source.find(u"v1") == std::u16string::npos);
  assert(shadow_output.source.find(u"v2") == std::u16string::npos);

  const std::u16string untouched = u"local meaningfulName=1\nreturn meaningfulName";
  auto untouched_ast = prometheus::parse(untouched);
  const auto untouched_result = prometheus::rename_generated(untouched, *untouched_ast.root);
  assert(untouched_result.renamed_bindings == 0);
  assert(untouched_result.source == untouched);
}
