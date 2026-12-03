#include "gui/wallet_agent_bridge.hpp"
#include "test_require.hpp"
using namespace q512::gui;
int main(){
 Q512_REQUIRE(FormatQ512Amount(0)=="0.00000000 Q512");
 Q512_REQUIRE(FormatQ512Amount(1)=="0.00000001 Q512");
 Q512_REQUIRE(FormatQ512Amount(100000000)=="1.00000000 Q512");
 Q512_REQUIRE(FormatQ512Amount(125000000)=="1.25000000 Q512");
}
