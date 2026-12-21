# Fracture

레이어를 불규칙한 파편으로 깨뜨리는 After Effects 이펙트입니다 (CC Pixel Polly 상위호환 목표).
조각마다 원본 픽셀을 그대로 들고 3D로 날아가기 때문에 마스크로 가린 것이 아니라 실제로 떨어져 나간 것처럼 보이고,
조각이 빠진 자리는 투명해집니다. 8/16/32bpc, Multi-Frame Rendering을 지원합니다.

설치 위치: `Effect > Simulation > Fracture`

## 주요 파라미터

| 그룹 | 파라미터 | 설명 |
|---|---|---|
| Shatter | **Destruction** | 파괴 정도 0~100%. 이걸 키프레임해서 애니메이션합니다. |
| | Pattern | Voronoi(불규칙) / Glass(방사형 유리) / Triangles / Bricks |
| | Shard Size, Size Variation | 조각 크기와 크기 편차 |
| | Smaller Near Impact | 충격 지점 근처일수록 조각이 잘게 |
| | **Seed** | 파편 모양을 바꾸는 시드 |
| | **Freeze Broken Pieces** | 레이어 내용이 움직여도 떨어져 나간 조각은 그 순간의 프레임으로 멈춤. At First Break = 처음 깨진 순간 한 프레임, At Each Piece's Break = 조각마다 자기가 깨진 순간 (Freeze Frames 개수만큼 나눠서 가져옴, 많을수록 정확하지만 메모리 사용 증가) |
| Impact & Order | Break Order | 충격 지점에서 퍼지기 / 한 방향으로 쓸기 / 랜덤 / Timing Layer(밝기 순서) |
| | Impact Point, Sweep Direction, Order Randomness | 깨지는 순서 조절 |
| Mask | Break Area | 레이어 전체 / 모든 마스크 / 선택한 마스크 |
| | Invert Area, Area Feather | 영역 반전, 경계 부드럽게 |
| Cracks | Show Cracks, Crack Lead … | 떨어지기 전에 금이 먼저 보이게 (Lead = 몇 % 먼저 보일지) |
| Physics | Motion Time | Real Time After Break: 깨진 순간부터 실제 시간으로 낙하 / Driven by Destruction: Destruction 값이 곧 진행도 |
| | **Gravity Direction / Strength / Depth** | 중력 방향(180° = 아래), 세기, 깊이(+ 는 카메라 쪽) |
| | Explosion Force, Depth Force, Rotation, Air Resistance | 튀는 힘, 회전, 감속 |
| Floor | Floor Collision, Position, Bounce, Friction | 바닥 충돌과 튕김 (바닥은 중력에 수직인 선) |
| Shard Look | Thickness, Side Color, Back Face, Face Shading | 조각 두께와 옆면/뒷면 표현 |
| Lighting | Built-in / Comp Lights | 내장 조명 또는 컴프의 라이트 레이어 사용 |
| Fade Out | Fade / Shrink / Burn | 깨진 뒤 일정 시간이 지나면 사라지거나 작아짐. Burn은 조각이 한쪽 가장자리부터 불씨 테두리를 남기며 타서 사라짐 (Burn Space(Flat on Screen = 조각이 돌아가도 불 모양이 찌그러지지 않음 / On Piece Surface = 조각 표면에 붙어서 같이 돌아감), Burn Ember Width/Char Width/Ember Color(타는 끝)/Ember Color 2(안쪽, 그라데이션)/Glow/Char Color/Noise Size/Raggedness로 조절, Glow 100% 초과 밝기는 32bpc에서만 보임) |
| Camera | Built-in Perspective / Comp Camera / Orthographic | Comp Camera는 2D 레이어에 적용하세요 |
| Render | Output, Motion Blur, Extend Bounds | 전체/조각만/남은 부분만, 모션 블러, 레이어 밖으로 그릴 여유 |
| Roughen Edges | Edge Roughness, Scale, Detail | 깨진 선을 울퉁불퉁하게. 떨어진 조각과 남은 자리의 가장자리가 똑같이 맞물리고 금도 같은 선을 따라갑니다 (옆면 두께는 직선 유지). 레이어 테두리에 닿은 조각의 바깥 변도 울퉁불퉁해짐 |

### 마스크 사용 시 주의
AE는 이펙트보다 마스크를 먼저 적용하므로, 마스크 모드가 Add면 마스크 바깥이 이미 잘려 보이지 않습니다.
**마스크 모드를 None으로 두고** Break Area를 `All Masks` 또는 `Selected Mask`로 바꾸세요.

## 빌드
- Windows (MinGW 크로스 빌드): `AE_SDK=.../Examples native/build_windows.sh`
- macOS: `AE_SDK=.../Examples native/build_mac.sh` → `build/mac/Fracture.plugin`
- 엔진 오프라인 렌더: `g++ -O2 -std=c++17 -pthread tests/render_test.cpp -o render_test`
- 가짜 AE 호스트 테스트(ASan): `AE_SDK=... tests/run_mock.sh in.rgba W H out.rgba 8 2=60`

AE SDK는 Adobe 라이선스라 저장소에 포함하지 않습니다.
