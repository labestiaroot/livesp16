#include "engine/mix/Mixer.h"
#include "engine/mix/MixerInternal.h"

#include <array>
#include <bit>
#include <cstdint>

namespace engine::mix
{
using detail::clampi;
using detail::faderGain;
using detail::kN;
using detail::panGains;
using detail::roundIndex;
using detail::sanitise;
using detail::sanitiseRack;
using detail::sendGain;

// Precomputed IEEE-754 bit patterns for outputTrimGain(0..1023), matching
// static_cast<float>(std::pow(10.0, (-60.0 + (i - 1) * (60.0 / 1022.0)) / 20.0)) in .rodata with zero
// runtime initialization guards.
inline constexpr std::array<std::uint32_t, 1024> kOutputTrimBits{{
    0x00000000u, 0x3a83126fu, 0x3a83f5ffu, 0x3a84db1bu, 0x3a85c1c4u, 0x3a86a9feu, 0x3a8793cbu, 0x3a887f2eu, 0x3a896c2au,
    0x3a8a5ac1u, 0x3a8b4af6u, 0x3a8c3cccu, 0x3a8d3046u, 0x3a8e2567u, 0x3a8f1c32u, 0x3a9014a9u, 0x3a910ecfu, 0x3a920aa8u,
    0x3a930836u, 0x3a94077cu, 0x3a95087du, 0x3a960b3du, 0x3a970fbeu, 0x3a981603u, 0x3a991e0fu, 0x3a9a27e6u, 0x3a9b338bu,
    0x3a9c4100u, 0x3a9d5048u, 0x3a9e6168u, 0x3a9f7462u, 0x3aa0893au, 0x3aa19ff2u, 0x3aa2b88eu, 0x3aa3d311u, 0x3aa4ef7fu,
    0x3aa60ddbu, 0x3aa72e27u, 0x3aa85069u, 0x3aa974a2u, 0x3aaa9ad6u, 0x3aabc30au, 0x3aaced3fu, 0x3aae197bu, 0x3aaf47bfu,
    0x3ab07811u, 0x3ab1aa73u, 0x3ab2dee8u, 0x3ab41575u, 0x3ab54e1eu, 0x3ab688e5u, 0x3ab7c5cfu, 0x3ab904dfu, 0x3aba4619u,
    0x3abb8980u, 0x3abccf19u, 0x3abe16e8u, 0x3abf60efu, 0x3ac0ad34u, 0x3ac1fbb9u, 0x3ac34c83u, 0x3ac49f96u, 0x3ac5f4f6u,
    0x3ac74ca6u, 0x3ac8a6abu, 0x3aca0309u, 0x3acb61c3u, 0x3accc2dfu, 0x3ace265fu, 0x3acf8c49u, 0x3ad0f4a0u, 0x3ad25f69u,
    0x3ad3cca8u, 0x3ad53c61u, 0x3ad6ae98u, 0x3ad82352u, 0x3ad99a93u, 0x3adb145fu, 0x3adc90bcu, 0x3ade0fadu, 0x3adf9137u,
    0x3ae1155eu, 0x3ae29c27u, 0x3ae42596u, 0x3ae5b1b1u, 0x3ae7407bu, 0x3ae8d1fau, 0x3aea6631u, 0x3aebfd27u, 0x3aed96dfu,
    0x3aef335eu, 0x3af0d2aau, 0x3af274c7u, 0x3af419b9u, 0x3af5c186u, 0x3af76c34u, 0x3af919c6u, 0x3afaca41u, 0x3afc7dacu,
    0x3afe340bu, 0x3affed62u, 0x3b00d4dcu, 0x3b01b489u, 0x3b0295bau, 0x3b037872u, 0x3b045cb3u, 0x3b054281u, 0x3b0629deu,
    0x3b0712cdu, 0x3b07fd50u, 0x3b08e96au, 0x3b09d71eu, 0x3b0ac66fu, 0x3b0bb75fu, 0x3b0ca9f2u, 0x3b0d9e29u, 0x3b0e9409u,
    0x3b0f8b94u, 0x3b1084ccu, 0x3b117fb5u, 0x3b127c52u, 0x3b137aa5u, 0x3b147ab2u, 0x3b157c7bu, 0x3b168004u, 0x3b178550u,
    0x3b188c61u, 0x3b19953bu, 0x3b1a9fe1u, 0x3b1bac55u, 0x3b1cba9cu, 0x3b1dcab8u, 0x3b1edcadu, 0x3b1ff07du, 0x3b21062cu,
    0x3b221dbdu, 0x3b233733u, 0x3b245292u, 0x3b256fddu, 0x3b268f18u, 0x3b27b045u, 0x3b28d368u, 0x3b29f885u, 0x3b2b1f9eu,
    0x3b2c48b8u, 0x3b2d73d6u, 0x3b2ea0fbu, 0x3b2fd02bu, 0x3b310169u, 0x3b3234b9u, 0x3b336a1fu, 0x3b34a19eu, 0x3b35db3au,
    0x3b3716f6u, 0x3b3854d6u, 0x3b3994deu, 0x3b3ad712u, 0x3b3c1b76u, 0x3b3d620cu, 0x3b3eaadau, 0x3b3ff5e2u, 0x3b414329u,
    0x3b4292b3u, 0x3b43e483u, 0x3b45389eu, 0x3b468f07u, 0x3b47e7c3u, 0x3b4942d5u, 0x3b4aa042u, 0x3b4c000eu, 0x3b4d623cu,
    0x3b4ec6d1u, 0x3b502dd2u, 0x3b519741u, 0x3b530324u, 0x3b54717fu, 0x3b55e256u, 0x3b5755aeu, 0x3b58cb8au, 0x3b5a43efu,
    0x3b5bbee1u, 0x3b5d3c66u, 0x3b5ebc81u, 0x3b603f37u, 0x3b61c48cu, 0x3b634c85u, 0x3b64d727u, 0x3b666476u, 0x3b67f476u,
    0x3b69872du, 0x3b6b1ca0u, 0x3b6cb4d2u, 0x3b6e4fc9u, 0x3b6fed89u, 0x3b718e18u, 0x3b73317au, 0x3b74d7b4u, 0x3b7680ccu,
    0x3b782cc5u, 0x3b79dba5u, 0x3b7b8d71u, 0x3b7d422fu, 0x3b7ef9e3u, 0x3b805a49u, 0x3b813921u, 0x3b82197cu, 0x3b82fb5cu,
    0x3b83dec4u, 0x3b84c3b8u, 0x3b85aa38u, 0x3b869249u, 0x3b877bedu, 0x3b886727u, 0x3b8953f9u, 0x3b8a4266u, 0x3b8b3271u,
    0x3b8c241cu, 0x3b8d176cu, 0x3b8e0c62u, 0x3b8f0301u, 0x3b8ffb4cu, 0x3b90f546u, 0x3b91f0f3u, 0x3b92ee54u, 0x3b93ed6du,
    0x3b94ee41u, 0x3b95f0d3u, 0x3b96f526u, 0x3b97fb3du, 0x3b99031bu, 0x3b9a0cc3u, 0x3b9b1838u, 0x3b9c257eu, 0x3b9d3497u,
    0x3b9e4587u, 0x3b9f5851u, 0x3ba06cf7u, 0x3ba1837fu, 0x3ba29be9u, 0x3ba3b63bu, 0x3ba4d276u, 0x3ba5f0a0u, 0x3ba710b9u,
    0x3ba832c8u, 0x3ba956cdu, 0x3baa7cceu, 0x3baba4cdu, 0x3baccecfu, 0x3badfad5u, 0x3baf28e4u, 0x3bb05900u, 0x3bb18b2cu,
    0x3bb2bf6bu, 0x3bb3f5c2u, 0x3bb52e33u, 0x3bb668c3u, 0x3bb7a575u, 0x3bb8e44du, 0x3bba254eu, 0x3bbb687du, 0x3bbcadddu,
    0x3bbdf571u, 0x3bbf3f3fu, 0x3bc08b49u, 0x3bc1d993u, 0x3bc32a22u, 0x3bc47cf9u, 0x3bc5d21du, 0x3bc72991u, 0x3bc88359u,
    0x3bc9df79u, 0x3bcb3df6u, 0x3bcc9ed3u, 0x3bce0215u, 0x3bcf67c0u, 0x3bd0cfd8u, 0x3bd23a61u, 0x3bd3a75fu, 0x3bd516d7u,
    0x3bd688cdu, 0x3bd7fd46u, 0x3bd97445u, 0x3bdaedcfu, 0x3bdc69e8u, 0x3bdde896u, 0x3bdf69dcu, 0x3be0edbeu, 0x3be27443u,
    0x3be3fd6du, 0x3be58942u, 0x3be717c6u, 0x3be8a8feu, 0x3bea3ceeu, 0x3bebd39cu, 0x3bed6d0cu, 0x3bef0943u, 0x3bf0a845u,
    0x3bf24a18u, 0x3bf3eec1u, 0x3bf59644u, 0x3bf740a6u, 0x3bf8edecu, 0x3bfa9e1bu, 0x3bfc5139u, 0x3bfe074bu, 0x3bffc055u,
    0x3c00be2eu, 0x3c019db4u, 0x3c027ebdu, 0x3c03614du, 0x3c044566u, 0x3c052b0cu, 0x3c061240u, 0x3c06fb06u, 0x3c07e55fu,
    0x3c08d150u, 0x3c09bedau, 0x3c0aae01u, 0x3c0b9ec7u, 0x3c0c912fu, 0x3c0d853bu, 0x3c0e7af0u, 0x3c0f724fu, 0x3c106b5bu,
    0x3c116618u, 0x3c126288u, 0x3c1360afu, 0x3c14608fu, 0x3c15622bu, 0x3c166586u, 0x3c176aa3u, 0x3c187186u, 0x3c197a32u,
    0x3c1a84a8u, 0x3c1b90eeu, 0x3c1c9f05u, 0x3c1daef1u, 0x3c1ec0b5u, 0x3c1fd455u, 0x3c20e9d3u, 0x3c220133u, 0x3c231a78u,
    0x3c2435a5u, 0x3c2552beu, 0x3c2671c6u, 0x3c2792c0u, 0x3c28b5b0u, 0x3c29da99u, 0x3c2b017fu, 0x3c2c2a64u, 0x3c2d554du,
    0x3c2e823du, 0x3c2fb138u, 0x3c30e240u, 0x3c32155au, 0x3c334a8au, 0x3c3481d2u, 0x3c35bb36u, 0x3c36f6bbu, 0x3c383463u,
    0x3c397433u, 0x3c3ab62eu, 0x3c3bfa59u, 0x3c3d40b6u, 0x3c3e8949u, 0x3c3fd417u, 0x3c412124u, 0x3c427073u, 0x3c43c207u,
    0x3c4515e6u, 0x3c466c13u, 0x3c47c492u, 0x3c491f68u, 0x3c4a7c97u, 0x3c4bdc25u, 0x3c4d3e15u, 0x3c4ea26bu, 0x3c50092cu,
    0x3c51725cu, 0x3c52ddffu, 0x3c544c1au, 0x3c55bcb0u, 0x3c572fc6u, 0x3c58a560u, 0x3c5a1d83u, 0x3c5b9833u, 0x3c5d1574u,
    0x3c5e954bu, 0x3c6017bdu, 0x3c619cceu, 0x3c632482u, 0x3c64aedeu, 0x3c663be7u, 0x3c67cba1u, 0x3c695e12u, 0x3c6af33du,
    0x3c6c8b27u, 0x3c6e25d5u, 0x3c6fc34du, 0x3c716393u, 0x3c7306abu, 0x3c74ac9bu, 0x3c765567u, 0x3c780115u, 0x3c79afa9u,
    0x3c7b6129u, 0x3c7d159au, 0x3c7ecd00u, 0x3c8043b1u, 0x3c812261u, 0x3c820295u, 0x3c82e44du, 0x3c83c78eu, 0x3c84ac59u,
    0x3c8592b1u, 0x3c867a99u, 0x3c876414u, 0x3c884f24u, 0x3c893bccu, 0x3c8a2a0fu, 0x3c8b19f0u, 0x3c8c0b71u, 0x3c8cfe96u,
    0x3c8df360u, 0x3c8ee9d4u, 0x3c8fe1f3u, 0x3c90dbc2u, 0x3c91d742u, 0x3c92d477u, 0x3c93d363u, 0x3c94d40au, 0x3c95d66eu,
    0x3c96da93u, 0x3c97e07cu, 0x3c98e82cu, 0x3c99f1a5u, 0x3c9afcebu, 0x3c9c0a01u, 0x3c9d18ebu, 0x3c9e29abu, 0x3c9f3c44u,
    0x3ca050bau, 0x3ca16710u, 0x3ca27f49u, 0x3ca39969u, 0x3ca4b573u, 0x3ca5d369u, 0x3ca6f351u, 0x3ca8152cu, 0x3ca938feu,
    0x3caa5ecbu, 0x3cab8696u, 0x3cacb063u, 0x3caddc35u, 0x3caf0a0fu, 0x3cb039f5u, 0x3cb16bebu, 0x3cb29ff4u, 0x3cb3d614u,
    0x3cb50e4eu, 0x3cb648a7u, 0x3cb78521u, 0x3cb8c3c1u, 0x3cba048au, 0x3cbb477fu, 0x3cbc8ca6u, 0x3cbdd401u, 0x3cbf1d94u,
    0x3cc06964u, 0x3cc1b773u, 0x3cc307c7u, 0x3cc45a63u, 0x3cc5af4au, 0x3cc70681u, 0x3cc8600du, 0x3cc9bbf0u, 0x3ccb1a2fu,
    0x3ccc7aceu, 0x3ccdddd2u, 0x3ccf433du, 0x3cd0ab16u, 0x3cd2155fu, 0x3cd3821du, 0x3cd4f154u, 0x3cd66309u, 0x3cd7d740u,
    0x3cd94dfdu, 0x3cdac745u, 0x3cdc431bu, 0x3cddc185u, 0x3cdf4288u, 0x3ce0c626u, 0x3ce24c65u, 0x3ce3d54bu, 0x3ce560dau,
    0x3ce6ef18u, 0x3ce88009u, 0x3cea13b2u, 0x3cebaa19u, 0x3ced4341u, 0x3ceedf2fu, 0x3cf07de8u, 0x3cf21f72u, 0x3cf3c3d0u,
    0x3cf56b08u, 0x3cf7151fu, 0x3cf8c21au, 0x3cfa71fdu, 0x3cfc24cfu, 0x3cfdda93u, 0x3cff934fu, 0x3d00a784u, 0x3d0186e2u,
    0x3d0267c4u, 0x3d034a2cu, 0x3d042e1eu, 0x3d05139bu, 0x3d05faa6u, 0x3d06e343u, 0x3d07cd73u, 0x3d08b93au, 0x3d09a69bu,
    0x3d0a9597u, 0x3d0b8633u, 0x3d0c7870u, 0x3d0d6c52u, 0x3d0e61dbu, 0x3d0f590eu, 0x3d1051efu, 0x3d114c80u, 0x3d1248c4u,
    0x3d1346bdu, 0x3d144670u, 0x3d1547dfu, 0x3d164b0cu, 0x3d174ffcu, 0x3d1856b0u, 0x3d195f2du, 0x3d1a6975u, 0x3d1b758bu,
    0x3d1c8373u, 0x3d1d932fu, 0x3d1ea4c3u, 0x3d1fb832u, 0x3d20cd80u, 0x3d21e4aeu, 0x3d22fdc2u, 0x3d2418bdu, 0x3d2535a4u,
    0x3d265479u, 0x3d277540u, 0x3d2897fdu, 0x3d29bcb3u, 0x3d2ae364u, 0x3d2c0c16u, 0x3d2d36cau, 0x3d2e6385u, 0x3d2f924au,
    0x3d30c31du, 0x3d31f601u, 0x3d332afau, 0x3d34620bu, 0x3d359b39u, 0x3d36d686u, 0x3d3813f6u, 0x3d39538eu, 0x3d3a9550u,
    0x3d3bd941u, 0x3d3d1f65u, 0x3d3e67bfu, 0x3d3fb253u, 0x3d40ff24u, 0x3d424e38u, 0x3d439f92u, 0x3d44f335u, 0x3d464925u,
    0x3d47a168u, 0x3d48fc00u, 0x3d4a58f2u, 0x3d4bb842u, 0x3d4d19f3u, 0x3d4e7e0bu, 0x3d4fe48du, 0x3d514d7du, 0x3d52b8e1u,
    0x3d5426bau, 0x3d559710u, 0x3d5709e4u, 0x3d587f3du, 0x3d59f71du, 0x3d5b718bu, 0x3d5cee89u, 0x3d5e6e1du, 0x3d5ff04au,
    0x3d617517u, 0x3d62fc86u, 0x3d64869du, 0x3d661360u, 0x3d67a2d4u, 0x3d6934fdu, 0x3d6ac9e1u, 0x3d6c6183u, 0x3d6dfbe9u,
    0x3d6f9918u, 0x3d713914u, 0x3d72dbe3u, 0x3d748188u, 0x3d762a0au, 0x3d77d56du, 0x3d7983b5u, 0x3d7b34e9u, 0x3d7ce90du,
    0x3d7ea026u, 0x3d802d1du, 0x3d810ba6u, 0x3d81ebb2u, 0x3d82cd43u, 0x3d83b05bu, 0x3d8494feu, 0x3d857b2du, 0x3d8662edu,
    0x3d874c3eu, 0x3d883725u, 0x3d8923a4u, 0x3d8a11bdu, 0x3d8b0173u, 0x3d8bf2cau, 0x3d8ce5c4u, 0x3d8dda63u, 0x3d8ed0abu,
    0x3d8fc89fu, 0x3d90c242u, 0x3d91bd96u, 0x3d92ba9eu, 0x3d93b95du, 0x3d94b9d7u, 0x3d95bc0eu, 0x3d96c005u, 0x3d97c5c0u,
    0x3d98cd41u, 0x3d99d68bu, 0x3d9ae1a3u, 0x3d9bee89u, 0x3d9cfd43u, 0x3d9e0dd3u, 0x3d9f203cu, 0x3da03481u, 0x3da14aa6u,
    0x3da262aeu, 0x3da37c9cu, 0x3da49874u, 0x3da5b639u, 0x3da6d5edu, 0x3da7f795u, 0x3da91b34u, 0x3daa40cdu, 0x3dab6865u,
    0x3dac91fdu, 0x3dadbd9au, 0x3daeeb3fu, 0x3db01af0u, 0x3db14cb0u, 0x3db28082u, 0x3db3b66cu, 0x3db4ee6fu, 0x3db62890u,
    0x3db764d3u, 0x3db8a33au, 0x3db9e3cbu, 0x3dbb2688u, 0x3dbc6b75u, 0x3dbdb296u, 0x3dbefbf0u, 0x3dc04785u, 0x3dc1955au,
    0x3dc2e572u, 0x3dc437d2u, 0x3dc58c7eu, 0x3dc6e378u, 0x3dc83cc7u, 0x3dc9986du, 0x3dcaf66eu, 0x3dcc56cfu, 0x3dcdb994u,
    0x3dcf1ec1u, 0x3dd0865au, 0x3dd1f063u, 0x3dd35ce1u, 0x3dd4cbd8u, 0x3dd63d4cu, 0x3dd7b141u, 0x3dd927bcu, 0x3ddaa0c1u,
    0x3ddc1c55u, 0x3ddd9a7cu, 0x3ddf1b3au, 0x3de09e95u, 0x3de2248fu, 0x3de3ad2fu, 0x3de53879u, 0x3de6c671u, 0x3de8571bu,
    0x3de9ea7eu, 0x3deb809cu, 0x3ded197cu, 0x3deeb522u, 0x3df05392u, 0x3df1f4d2u, 0x3df398e7u, 0x3df53fd4u, 0x3df6e9a0u,
    0x3df89650u, 0x3dfa45e7u, 0x3dfbf86cu, 0x3dfdade3u, 0x3dff6652u, 0x3e0090dfu, 0x3e017015u, 0x3e0250d0u, 0x3e033310u,
    0x3e0416d9u, 0x3e04fc2eu, 0x3e05e310u, 0x3e06cb84u, 0x3e07b58bu, 0x3e08a129u, 0x3e098e60u, 0x3e0a7d32u, 0x3e0b6da3u,
    0x3e0c5fb6u, 0x3e0d536cu, 0x3e0e48cau, 0x3e0f3fd2u, 0x3e103887u, 0x3e1132ecu, 0x3e122f03u, 0x3e132cd0u, 0x3e142c56u,
    0x3e152d97u, 0x3e163097u, 0x3e173559u, 0x3e183bdfu, 0x3e19442du, 0x3e1a4e47u, 0x3e1b5a2eu, 0x3e1c67e6u, 0x3e1d7772u,
    0x3e1e88d6u, 0x3e1f9c15u, 0x3e20b131u, 0x3e21c82fu, 0x3e22e110u, 0x3e23fbdau, 0x3e25188fu, 0x3e263731u, 0x3e2757c6u,
    0x3e287a4fu, 0x3e299ed1u, 0x3e2ac54fu, 0x3e2bedccu, 0x3e2d184cu, 0x3e2e44d2u, 0x3e2f7362u, 0x3e30a3ffu, 0x3e31d6adu,
    0x3e330b70u, 0x3e34424au, 0x3e357b40u, 0x3e36b656u, 0x3e37f38fu, 0x3e3932eeu, 0x3e3a7478u, 0x3e3bb830u, 0x3e3cfe1au,
    0x3e3e463au, 0x3e3f9094u, 0x3e40dd2bu, 0x3e422c04u, 0x3e437d22u, 0x3e44d089u, 0x3e46263eu, 0x3e477e44u, 0x3e48d89fu,
    0x3e4a3553u, 0x3e4b9465u, 0x3e4cf5d8u, 0x3e4e59b1u, 0x3e4fbff4u, 0x3e5128a5u, 0x3e5293c8u, 0x3e540162u, 0x3e557176u,
    0x3e56e40au, 0x3e585920u, 0x3e59d0bfu, 0x3e5b4aeau, 0x3e5cc7a5u, 0x3e5e46f5u, 0x3e5fc8dfu, 0x3e614d66u, 0x3e62d491u,
    0x3e645e62u, 0x3e65eadfu, 0x3e677a0du, 0x3e690befu, 0x3e6aa08cu, 0x3e6c37e7u, 0x3e6dd205u, 0x3e6f6eebu, 0x3e710e9eu,
    0x3e72b122u, 0x3e74567eu, 0x3e75feb5u, 0x3e77a9ccu, 0x3e7957c9u, 0x3e7b08b0u, 0x3e7cbc87u, 0x3e7e7353u, 0x3e80168cu,
    0x3e80f4efu, 0x3e81d4d3u, 0x3e82b63cu, 0x3e83992cu, 0x3e847da7u, 0x3e8563aeu, 0x3e864b44u, 0x3e87346du, 0x3e881f2au,
    0x3e890b7fu, 0x3e89f96fu, 0x3e8ae8fbu, 0x3e8bda27u, 0x3e8cccf6u, 0x3e8dc16bu, 0x3e8eb788u, 0x3e8faf50u, 0x3e90a8c6u,
    0x3e91a3eeu, 0x3e92a0c9u, 0x3e939f5cu, 0x3e949fa8u, 0x3e95a1b2u, 0x3e96a57cu, 0x3e97ab08u, 0x3e98b25bu, 0x3e99bb77u,
    0x3e9ac65fu, 0x3e9bd316u, 0x3e9ce1a0u, 0x3e9df200u, 0x3e9f0439u, 0x3ea0184eu, 0x3ea12e42u, 0x3ea24618u, 0x3ea35fd5u,
    0x3ea47b7bu, 0x3ea5990du, 0x3ea6b88fu, 0x3ea7da04u, 0x3ea8fd6fu, 0x3eaa22d5u, 0x3eab4a38u, 0x3eac739cu, 0x3ead9f04u,
    0x3eaecc74u, 0x3eaffbefu, 0x3eb12d7au, 0x3eb26116u, 0x3eb396c9u, 0x3eb4ce96u, 0x3eb6087fu, 0x3eb7448au, 0x3eb882bau,
    0x3eb9c312u, 0x3ebb0596u, 0x3ebc4a4au, 0x3ebd9132u, 0x3ebeda51u, 0x3ec025acu, 0x3ec17346u, 0x3ec2c323u, 0x3ec41548u,
    0x3ec569b7u, 0x3ec6c076u, 0x3ec81987u, 0x3ec974f0u, 0x3ecad2b4u, 0x3ecc32d7u, 0x3ecd955du, 0x3ecefa4bu, 0x3ed061a5u,
    0x3ed1cb6fu, 0x3ed337acu, 0x3ed4a662u, 0x3ed61795u, 0x3ed78b49u, 0x3ed90182u, 0x3eda7a45u, 0x3edbf596u, 0x3edd737au,
    0x3edef3f4u, 0x3ee0770au, 0x3ee1fcc0u, 0x3ee3851bu, 0x3ee5101fu, 0x3ee69dd1u, 0x3ee82e35u, 0x3ee9c150u, 0x3eeb5728u,
    0x3eecefbfu, 0x3eee8b1du, 0x3ef02944u, 0x3ef1ca3bu, 0x3ef36e05u, 0x3ef514a8u, 0x3ef6be29u, 0x3ef86a8du, 0x3efa19d9u,
    0x3efbcc11u, 0x3efd813bu, 0x3eff395cu, 0x3f007a3du, 0x3f01594cu, 0x3f0239dfu, 0x3f031bf7u, 0x3f03ff98u, 0x3f04e4c5u,
    0x3f05cb7fu, 0x3f06b3cau, 0x3f079da8u, 0x3f08891cu, 0x3f097629u, 0x3f0a64d1u, 0x3f0b5518u, 0x3f0c4700u, 0x3f0d3a8cu,
    0x3f0e2fbeu, 0x3f0f269bu, 0x3f101f24u, 0x3f11195du, 0x3f121548u, 0x3f1312e8u, 0x3f141241u, 0x3f151355u, 0x3f161627u,
    0x3f171abbu, 0x3f182113u, 0x3f192933u, 0x3f1a331du, 0x3f1b3ed5u, 0x3f1c4c5du, 0x3f1d5bbau, 0x3f1e6ceeu, 0x3f1f7ffcu,
    0x3f2094e7u, 0x3f21abb4u, 0x3f22c464u, 0x3f23defcu, 0x3f24fb7fu, 0x3f2619efu, 0x3f273a51u, 0x3f285ca7u, 0x3f2980f5u,
    0x3f2aa73fu, 0x3f2bcf88u, 0x3f2cf9d4u, 0x3f2e2625u, 0x3f2f547fu, 0x3f3084e7u, 0x3f31b75fu, 0x3f32ebebu, 0x3f34228fu,
    0x3f355b4eu, 0x3f36962cu, 0x3f37d32du, 0x3f391254u, 0x3f3a53a5u, 0x3f3b9725u, 0x3f3cdcd5u, 0x3f3e24bcu, 0x3f3f6edbu,
    0x3f40bb38u, 0x3f4209d5u, 0x3f435ab8u, 0x3f44ade4u, 0x3f46035cu, 0x3f475b25u, 0x3f48b544u, 0x3f4a11bbu, 0x3f4b708fu,
    0x3f4cd1c4u, 0x3f4e355eu, 0x3f4f9b62u, 0x3f5103d4u, 0x3f526eb7u, 0x3f53dc10u, 0x3f554be3u, 0x3f56be36u, 0x3f58330bu,
    0x3f59aa67u, 0x3f5b244fu, 0x3f5ca0c7u, 0x3f5e1fd4u, 0x3f5fa17au, 0x3f6125bdu, 0x3f62aca3u, 0x3f64362fu, 0x3f65c266u,
    0x3f67514du, 0x3f68e2e9u, 0x3f6a773eu, 0x3f6c0e51u, 0x3f6da827u, 0x3f6f44c5u, 0x3f70e42fu, 0x3f72866au, 0x3f742b7bu,
    0x3f75d367u, 0x3f777e33u, 0x3f792be4u, 0x3f7adc7fu, 0x3f7c900au, 0x3f7e4688u, 0x3f800000u,
}};
static_assert(kOutputTrimBits.size() == 1024);
static_assert(kOutputTrimBits[0] == 0x00000000u);
static_assert(kOutputTrimBits[1] == 0x3a83126fu);
static_assert(kOutputTrimBits[1023] == 0x3f800000u);

float outputTrimGain(int index) noexcept
{
    return std::bit_cast<float>(kOutputTrimBits[static_cast<std::size_t>(clampi(index, 0, 1023))]);
}

// ---- Mixer cold setup / commands / queries ----

Mixer::Mixer() noexcept
{
    audible_.fill(0xFFFFu);
    for (auto& sc : trackRackBus_)
        sc.fill(-1);
    for (int s = 0; s < kScenes; ++s)
    {
        for (int t = 0; t < kTracks; ++t)
            retarget(s, t, 0);
        updateGates(s, 0);
    }
    for (int r = 0; r < kRackBuses; ++r)
        retargetRack(r, 0);
    updateRackGates(0);
    prepare(44100.0, kN);
}

void Mixer::prepare(double, int)
{
    // Every ramp lands on its target: the mixer starts settled at its parameters (our choice: no start-up ramps —
    // the research model's smoothers start at 1.0 and its mute fades in over the first 128 samples).
    for (int s = 0; s < kScenes; ++s)
    {
        const auto si = static_cast<std::size_t>(s);
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            for (auto& r : ramps_[si][ti])
                r.reset(r.target());
            sendBRamps_[si][ti].reset(sendBRamps_[si][ti].target());
            mute_[si][ti].reset(((audible_[si] >> t) & 1u) == 0);
        }
    }
    rackMod_ = {};
    rackOverride_ = {};
    rackOverridden_ = {};
    sendMod_ = {};
    sendOverride_ = {};
    sendOverridden_ = 0;
    rackIdleForXyMask_ = 0xFFFFu;
    for (int r = 0; r < kRackBuses; ++r)
    {
        retargetRack(r, 0);
        for (auto& lane : rackRamps_[static_cast<std::size_t>(r)])
            lane.reset(lane.target());
        rackSendBRamps_[static_cast<std::size_t>(r)].reset(rackSendBRamps_[static_cast<std::size_t>(r)].target());
        rackMute_[static_cast<std::size_t>(r)].reset(((audibleRacks_ >> r) & 1u) == 0);
    }
    busyRamps_.fill(0);
    busySendBRamps_.fill(0);
    unsettledMutes_.fill(0);
    hardCut_.fill(0);
    busyRackTrackMask_ = 0;
    busyRackRamps_ = 0;
    busyRackSendBRamps_ = 0;
    unsettledRackMutes_ = 0;
    rackOut_ = 0;
    rackResult_.fill({});
    rackTrackSummary_.fill({});
    for (auto& row : trackPeak_)
        row.fill(0.0f);
    returnRamp_.reset(faderGain(global(GlobalParam::SendReturnVolume)));
    returnBRamp_.reset(faderGain(global(GlobalParam::SendBReturnVolume)));
    masterRamp_.reset(faderGain(global(GlobalParam::MasterVolume)));
    trimRamp_.reset(outputTrimGain(global(GlobalParam::OutputTrim)));
    return_.clear();
    returnB_.clear();
    returnActive_ = false;
    returnBActive_ = false;
    sendUsed_ = false;
    sendBUsed_ = false;
    sendAIdleBlocks_ = 0;
    sendASleeping_ = false;
    lastSendAFx_ = nullptr;
    sendBIdleBlocks_ = 0;
    sendBSleeping_ = false;
    lastSendBFx_ = nullptr;
    masterFxIdleBlocks_ = 0;
    masterFxSleeping_ = false;
    lastMasterFx_ = nullptr;
    meters_ = {};
    metersDirty_ = false;
    rackMetersDirty_ = false;
    mainBusDirty_ = true;
    lastMainBusBuffers_ = nullptr;
}

const StripParams& Mixer::strip(int scene, int track) const noexcept
{
    return params_[static_cast<std::size_t>(clampi(scene, 0, kScenes - 1))]
                  [static_cast<std::size_t>(clampi(track, 0, kTracks - 1))];
}

StripParams Mixer::applied(int rack, int track) const noexcept
{
    return effective(clampi(rack, 0, kScenes - 1), clampi(track, 0, kTracks - 1));
}

bool Mixer::stepsMuted(int rack, int track) const noexcept
{
    return rack >= 0 && rack < kScenes && track >= 0 && track < kTracks &&
           ((stepMuted_[static_cast<std::size_t>(rack)] >> track) & 1u) != 0;
}

std::uint16_t Mixer::audibleMask(int rack) const noexcept
{
    return (rack >= 0 && rack < kScenes) ? audible_[static_cast<std::size_t>(rack)] : 0u;
}

void Mixer::updateBusyRackTrackBit(int rack) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const bool busy =
        busyRamps_[ri] != 0u || busySendBRamps_[ri] != 0u || unsettledMutes_[ri] != 0u || hardCut_[ri] != 0u;
    if (busy)
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ | (1u << rack));
    else
        busyRackTrackMask_ = static_cast<std::uint16_t>(busyRackTrackMask_ & ~(1u << rack));
}

void Mixer::setTrackRackBus(int scene, int track, int rackBus) noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return;
    if (rackBus < -1 || rackBus >= kRackBuses)
        return;
    const auto si = static_cast<std::size_t>(scene);
    trackRackBus_[si][static_cast<std::size_t>(track)] = static_cast<std::int8_t>(rackBus);
    if (rackBus >= 0)
    {
        sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
    }
    else
    {
        bool any = false;
        for (int t = 0; t < kTracks; ++t)
            if (trackRackBus_[si][static_cast<std::size_t>(t)] >= 0)
            {
                any = true;
                break;
            }
        if (any)
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ | (1u << scene));
        else
            sceneHasRackBus_ = static_cast<std::uint16_t>(sceneHasRackBus_ & ~(1u << scene));
    }
}

int Mixer::trackRackBus(int scene, int track) const noexcept
{
    if (scene < 0 || scene >= kScenes || track < 0 || track >= kTracks)
        return -1;
    return trackRackBus_[static_cast<std::size_t>(scene)][static_cast<std::size_t>(track)];
}

void Mixer::setRackBus(int /*scene*/, int rack, const RackBusParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kRackBuses)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams clean = sanitiseRack(p);
    const bool gateChanged = (rackParams_[ri].mute != clean.mute || rackParams_[ri].solo != clean.solo);
    rackParams_[ri] = clean;
    retargetRack(rack, frame);
    if (gateChanged)
        updateRackGates(frame);
}

const RackBusParams& Mixer::rackBus(int rack) const noexcept
{
    return rackParams_[static_cast<std::size_t>(clampi(rack, 0, kRackBuses - 1))];
}

StripParams Mixer::effective(int rack, int track) const noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    StripParams p = params_[ri][ti];
    const LockState& l = locks_[ri][ti];
    if (l.mask & 1u)
        p.volume = static_cast<std::uint8_t>(clampi(roundIndex(l.volume), 0, 127));
    if (l.mask & 2u)
        p.pan = static_cast<std::int8_t>(clampi(roundIndex(l.pan), -64, 64));
    if (l.mask & 4u)
        p.send = static_cast<std::uint8_t>(clampi(roundIndex(l.send), 0, 127));
    if (l.mask & 8u)
        p.mute = l.mute;
    // Modulation on top of the stored or locked value: an override replaces it, the offsets add, one clamp.
    const auto& m = mod_[ri][ti];
    const auto& o = override_[ri][ti];
    const std::uint8_t ov = overridden_[ri][ti];
    const auto modded = [&](int w, int base, int lo, int hi) noexcept
    {
        const auto wi = static_cast<std::size_t>(w);
        if ((ov >> w) & 1u)
            return clampi(roundIndex(o[wi] + m[wi]), lo, hi);
        return m[wi] != 0.0f ? clampi(base + roundIndex(m[wi]), lo, hi) : base;
    };
    p.volume = static_cast<std::uint8_t>(modded(0, p.volume, 0, 127));
    p.pan = static_cast<std::int8_t>(modded(1, p.pan, -64, 64));
    p.send = static_cast<std::uint8_t>(modded(2, p.send, 0, 127));
    p.sendB = static_cast<std::uint8_t>(modded(3, p.sendB, 0, 127));
    return p;
}

void Mixer::setModulation(int rack, int track, StripMod which, float offset, bool hasOverride, float override) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks || w >= 4)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (overridden_[ri][ti] & bit) != 0;
    float& m = mod_[ri][ti][w];
    float& o = override_[ri][ti][w];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    overridden_[ri][ti] =
        static_cast<std::uint8_t>(hasOverride ? overridden_[ri][ti] | bit : overridden_[ri][ti] & ~bit);
    retarget(rack, track, 0);
}

RackBusParams Mixer::effectiveRack(int rack) const noexcept
{
    const auto ri = static_cast<std::size_t>(clampi(rack, 0, kRackBuses - 1));
    RackBusParams p = rackParams_[ri];
    const auto& m = rackMod_[ri];
    const auto& o = rackOverride_[ri];
    const std::uint8_t ov = rackOverridden_[ri];
    const auto modded = [&](int w, int base, int lo, int hi) noexcept
    {
        const auto wi = static_cast<std::size_t>(w);
        if ((ov >> w) & 1u)
            return clampi(roundIndex(o[wi] + m[wi]), lo, hi);
        return m[wi] != 0.0f ? clampi(base + roundIndex(m[wi]), lo, hi) : base;
    };
    p.volume = static_cast<std::uint8_t>(modded(0, p.volume, 0, 127));
    p.pan = static_cast<std::int8_t>(modded(1, p.pan, -64, 64));
    p.send = static_cast<std::uint8_t>(modded(2, p.send, 0, 127));
    p.sendB = static_cast<std::uint8_t>(modded(3, p.sendB, 0, 127));
    return p;
}

RackBusParams Mixer::appliedRackBus(int rack) const noexcept
{
    return effectiveRack(rack);
}

void Mixer::setRackModulation(int rack, RackMod which, float offset, bool hasOverride, float override) noexcept
{
    const auto w = static_cast<std::size_t>(which);
    if (rack < 0 || rack >= kRackBuses || w >= 4)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto bit = static_cast<std::uint8_t>(1u << w);
    const bool had = (rackOverridden_[ri] & bit) != 0;
    float& m = rackMod_[ri][w];
    float& o = rackOverride_[ri][w];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    rackOverridden_[ri] =
        static_cast<std::uint8_t>(hasOverride ? rackOverridden_[ri] | bit : rackOverridden_[ri] & ~bit);
    retargetRack(rack, 0);
}

int Mixer::effectiveSendReturn(int bus) const noexcept
{
    const auto bi = static_cast<std::size_t>(bus == 1 ? 1 : 0);
    const auto gp = bi == 0 ? GlobalParam::SendReturnVolume : GlobalParam::SendBReturnVolume;
    const int base = globals_[static_cast<std::size_t>(gp)];
    if (((sendOverridden_ >> bi) & 1u) != 0)
        return clampi(roundIndex(sendOverride_[bi] + sendMod_[bi]), 0, 127);
    return sendMod_[bi] != 0.0f ? clampi(base + roundIndex(sendMod_[bi]), 0, 127) : base;
}

int Mixer::appliedSendReturn(int bus) const noexcept
{
    return effectiveSendReturn(bus);
}

void Mixer::setSendReturnModulation(int bus, float offset, bool hasOverride, float override) noexcept
{
    if (bus < 0 || bus >= 2)
        return;
    const auto bi = static_cast<std::size_t>(bus);
    const auto bit = static_cast<std::uint8_t>(1u << bi);
    const bool had = (sendOverridden_ & bit) != 0;
    float& m = sendMod_[bi];
    float& o = sendOverride_[bi];
    if (m == offset && had == hasOverride && (! hasOverride || o == override))
        return;
    m = offset;
    o = hasOverride ? override : 0.0f;
    sendOverridden_ = static_cast<std::uint8_t>(hasOverride ? sendOverridden_ | bit : sendOverridden_ & ~bit);
    auto& ramp = bi == 0 ? returnRamp_ : returnBRamp_;
    ramp.setTarget(faderGain(effectiveSendReturn(bus)), 0);
}

void Mixer::retarget(int rack, int track, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams p = effective(rack, track);
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = ramps_[ri][ti];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = sendBRamps_[ri][ti];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busySendBRamps_[ri] = static_cast<std::uint16_t>(busySendBRamps_[ri] | (1u << track));
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRamps_[ri] = static_cast<std::uint16_t>(busyRamps_[ri] | (1u << track));
            break;
        }
    updateBusyRackTrackBit(rack);
}

void Mixer::updateGates(int rack, int frame) noexcept
{
    // MIX-003 / SCN-012 (OQ-11): a track feeds the buses only if it is muted at neither the track nor the pattern level
    // and, when any solo is set at either level, it is soloed at either level. Changes go through the mute ramp.
    const auto ri = static_cast<std::size_t>(rack);
    std::uint16_t mute = patternMute_[ri], solo = patternSolo_[ri], baseMute = patternMute_[ri], lockMute = 0,
                  steps = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const StripParams p = effective(rack, t);
        const auto& own = params_[ri][static_cast<std::size_t>(t)];
        mute = static_cast<std::uint16_t>(mute | (p.mute ? 1u << t : 0u));
        solo = static_cast<std::uint16_t>(solo | (p.solo ? 1u << t : 0u));
        baseMute = static_cast<std::uint16_t>(baseMute | (own.mute ? 1u << t : 0u));
        steps = static_cast<std::uint16_t>(steps | (own.stopSteps ? 1u << t : 0u));
        if (p.mute && ! own.mute)
            lockMute = static_cast<std::uint16_t>(lockMute | 1u << t); // a step's MUTE lock (it silences its step)
    }
    const std::uint16_t soloMask = solo != 0 ? solo : 0xFFFFu;
    stepMuted_[ri] = static_cast<std::uint16_t>(steps & ~(~baseMute & soloMask));
    const auto audible = static_cast<std::uint16_t>((~mute & soloMask & ~steps) | (~lockMute & steps));
    std::uint32_t changed = static_cast<std::uint16_t>(audible ^ audible_[ri]);
    for (std::uint32_t t = 0; changed != 0; ++t, changed >>= 1)
        if (changed & 1u)
            mute_[ri][t].set(((audible >> t) & 1u) == 0, frame);
    audible_[ri] = audible;
    std::uint16_t unsettled = 0;
    for (int t = 0; t < kTracks; ++t)
        if (! mute_[ri][static_cast<std::size_t>(t)].settled())
            unsettled = static_cast<std::uint16_t>(unsettled | (1u << t));
    unsettledMutes_[ri] = unsettled;
    updateBusyRackTrackBit(rack);
    ++gatesRevision_;
}

void Mixer::setStrip(int rack, int track, const StripParams& p, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes || track < 0 || track >= kTracks)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    const auto ti = static_cast<std::size_t>(track);
    const StripParams clean = sanitise(p);
    const StripParams& old = params_[ri][ti];
    const bool gateChanged = (old.mute != clean.mute || old.solo != clean.solo || old.stopSteps != clean.stopSteps);
    params_[ri][ti] = clean;
    retarget(rack, track, frame);
    if (gateChanged)
        updateGates(rack, frame);
}

void Mixer::setGlobal(GlobalParam p, float value, int frame) noexcept
{
    const auto i = static_cast<std::size_t>(p);
    if (i >= globals_.size())
        return;
    const int v = roundIndex(value);
    switch (p)
    {
    case GlobalParam::MasterVolume:
        globals_[i] = clampi(v, 0, 127);
        masterRamp_.setTarget(faderGain(globals_[i]), frame);
        break;
    case GlobalParam::SendReturnVolume:
        globals_[i] = clampi(v, 0, 127);
        returnRamp_.setTarget(faderGain(effectiveSendReturn(0)), frame);
        break;
    case GlobalParam::SendBReturnVolume:
        globals_[i] = clampi(v, 0, 127);
        returnBRamp_.setTarget(faderGain(effectiveSendReturn(1)), frame);
        break;
    case GlobalParam::HeadphoneVolume:
        globals_[i] = clampi(v, 0, 127);
        break;
    case GlobalParam::SoftLimiter:
    case GlobalParam::MasterLimiter:
        globals_[i] = value >= 0.5f ? 1 : 0;
        break;
    case GlobalParam::OutputTrim:
        globals_[i] = clampi(v, 0, 1023);
        trimRamp_.setTarget(outputTrimGain(globals_[i]), frame);
        break;
    }
}

void Mixer::setPatternMuteSoloForRack(int rack, std::uint16_t mute, std::uint16_t solo, int frame) noexcept
{
    if (rack < 0 || rack >= kScenes)
        return;
    const auto ri = static_cast<std::size_t>(rack);
    if (patternMute_[ri] == mute && patternSolo_[ri] == solo)
        return;
    patternMute_[ri] = mute;
    patternSolo_[ri] = solo;
    updateGates(rack, frame);
}

void Mixer::setScene(int scene, int /*frame*/) noexcept
{
    // Non-destructive focus index update only (ADR-TWL-05): all 16 Racks remain concurrently armed and live.
    scene_ = scene & (kScenes - 1);
}

void Mixer::retargetRack(int rack, int frame) noexcept
{
    const auto ri = static_cast<std::size_t>(rack);
    const RackBusParams p = effectiveRack(rack);
    float gl = 1.0f, gr = 1.0f;
    panGains(p.pan, gl, gr);
    auto& r = rackRamps_[ri];
    r[kernels::PanL].setTarget(gl, frame);
    r[kernels::PanR].setTarget(gr, frame);
    r[kernels::Send].setTarget(sendGain(p.send), frame);
    r[kernels::Fader].setTarget(faderGain(p.volume), frame);
    auto& sb = rackSendBRamps_[ri];
    sb.setTarget(sendGain(p.sendB), frame);
    if (! sb.idle())
        busyRackSendBRamps_ |= 1u << rack;
    for (const auto& lane : r)
        if (! lane.idle())
        {
            busyRackRamps_ |= 1u << rack;
            break;
        }
}
} // namespace engine::mix
