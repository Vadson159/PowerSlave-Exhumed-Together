// См. world_sync.hpp. Хуки: SpawnMover (все моверы) и kexSlavePickupKey::OnTouch (ключи).
#include "world_sync.hpp"
#include <windows.h>
#include <MinHook.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <vector>
#include <intrin.h>
#include "map_reader.hpp"

namespace pse::world {
bool gatherTo(unsigned char* actor, float x, float y, float z);
namespace {
using Byte = unsigned char;
using SpawnFn = void*(__fastcall*)(void*, const char*, int, int);
using TouchFn = void(__fastcall*)(void*, void*);

constexpr std::uint32_t SpawnRva = 0x1d4e20, KeyTouchRva = 0x1d8a00, FactoryRva = 0x5a10a0;
constexpr std::uint32_t AiTickRva = 0x194ce0, AiDamageRva = 0x195050, ActorTickRva = 0x19f2d0, ChangeAnimRva = 0x1a1170, AiVtable = 0x527610;
constexpr std::uint32_t SectorsPtrRva = 0xa45968, SectorCountRva = 0xa45970, SectorStride = 0x88;
constexpr std::uint32_t PuppetVtable = 0x52d198, KeyVtable = 0x52c998;
// Имена классов — те самые строки движка (.rdata): фабрика получает указатель на них, свои копии не подставляем.
constexpr std::array<std::uint32_t, 6> ClassRva{0x52aec0, 0x52afd0, 0x52af18, 0x52af80, 0x52b6a8, 0x52b758};
constexpr std::array<const char*, 6> ClassName{"Door", "Lift", "LiftImmediate", "Floor", "DropPad", "FloatingPlatform"};
// Первые 16 байт функций (профиль точной сборки EXE; при несовпадении хуки не ставятся).
constexpr std::array<Byte, 16> SpawnPrefix{0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x57, 0x41, 0x56, 0x48, 0x83, 0xec, 0x30, 0x45, 0x8b, 0xf0};
constexpr std::array<Byte, 16> KeyPrefix{0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00};

constexpr std::array<Byte, 16> AiTickPrefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x80, 0x79, 0x40, 0x00, 0x48, 0x8b, 0xd9, 0x74, 0x25, 0x48};
constexpr std::array<Byte, 16> AiDamagePrefix{0x48, 0x89, 0x5c, 0x24, 0x20, 0x57, 0x48, 0x83, 0xec, 0x20, 0x66, 0x83, 0xb9, 0x7a, 0x01, 0x00};
// ActorTick (0x19f2d0) не сверяем: прокси хоста-игрока уже держит на нём свой хук и пропускает чужие акторы.
constexpr std::array<Byte, 16> ChangeAnimPrefix{0x48, 0x85, 0xd2, 0x0f, 0x84, 0xc6, 0x00, 0x00, 0x00, 0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89};
// InflictDamage(actor, источник, тип, количество): общая точка урона движка (враги, игроки, ловушки).
constexpr std::uint32_t DamageRva = 0x1a1370;
// Подбор предмета (consume: звук, сообщение на HUD, вспышка, удаление) и общий HUD-объект движка (глобал +0xa43e20: vtable +0x18 = сообщение,
// +0x20 = вспышка при уроне, +0x28 = вспышка при подборе). HUD в игре один — тела других игроков на хосте не должны давать хосту ни рамку урона,
// ни сообщений о подборе: вызовы HUD внутри Damage/подбора ЧУЖОГО тела пропускаются (звук и логика остаются).
constexpr std::uint32_t ConsumeRva = 0x1d8360, HudObjectRva = 0xa43e20;
constexpr std::array<Byte, 16> ConsumePrefix{0x40, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xc2, 0x48, 0x8b, 0xf9, 0x48, 0x8b, 0x91, 0x70};
using SinkFn = std::uintptr_t(__fastcall*)(void*, void*, void*, void*);
constexpr std::array<Byte, 16> DamagePrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
using DamageFn = void(__fastcall*)(void*, void*, int, short);
// SetAchievement(service, key, 0): единственный путь всех 20 ключей (DOC-63). service = *(base+0xaeaf80).
constexpr std::uint32_t AchRva = 0x184110, AchServiceRva = 0xaeaf80;
constexpr std::array<Byte, 16> AchPrefix{0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x81, 0xec, 0xb0, 0x00, 0x00, 0x00, 0x80, 0xb9, 0x1c};
constexpr std::array<const char*, 20> AchKey{"ACH_GOOD_ENDING", "ACH_BAD_ENDING", "ACH_TEAM_DOLL", "ACH_ALL_TEAM_DOLLS", "ACH_SANDALS", "ACH_MASK", "ACH_SHAWL",
    "ACH_ANKLETS", "ACH_SCEPTER", "ACH_FEATHER", "ACH_DEFEAT_SET", "ACH_DEFEAT_SELKIS", "ACH_DEFEAT_QUEEN", "ACH_FINISH_HARD", "ACH_FINISH_PHARAOH",
    "ACH_FINISH_NO_ANKAHS", "ACH_WEAPON_BOOST", "ACH_KILL_ENVIRONMENT", "ACH_KILL_MANTIS_MACHETE", "ACH_ALL_ANKAHS"};
using AchFn = std::uint8_t(__fastcall*)(void*, const char*, int);
// CallDelayedMapScript(int scriptNum, kexActor* instigator, float delay): диспетчер событий карты (тип 52/63: tag+1), уровень (номер 0) и
// привязка AngelScript (цепочки) идут через неё. Корневой вызов диспетчера отличаем по адресу возврата: код игры < 0x400000 (единственные вызовы оттуда — уровень (номер 0) и диспетчер событий).
constexpr std::uint32_t ScriptRva = 0x1f4a60, ScriptRootLo = 0x1000, ScriptRootHi = 0x400000; // цепочки AngelScript возвращаются в 0x4146d5
constexpr std::array<Byte, 16> ScriptPrefix{0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x08, 0x57, 0x48, 0x81, 0xec, 0xc0, 0x00, 0x00, 0x00, 0x65};
using ScriptFn = void(__fastcall*)(int, void*, float);
constexpr std::size_t QueueCap = 64;
struct State {
    Byte* base{};
    std::uint32_t tid{};
    Logger log{};
    SpawnFn spawn{};
    TouchFn keyTouch{};
    bool installed{}, active{}, replaying{}, client{};
    void* aiTick{}; void* aiDamage{}; void* damage{};
    Byte* ownActor{}; bool hostDamage{}, friendlyFire{}; std::uint64_t suppressedDamage{}, hostHits{}, friendlySuppressed{};
    std::uint64_t lastEnemyTick{}, enemyApplies{}, enemyMoves{};
    std::array<Mover, QueueCap> movers{};
    std::size_t head{}, count{};
    std::uint64_t localMovers{}, appliedMovers{}, busySkips{}, ticks{};
    struct Watch { int sector{-1}; unsigned left{}; } watch[4]{};
    int debugCls{-1}, debugType{}, debugSector{-1};
    std::uint16_t debugKeyBits{};
    bool debugTeleportOn{}; float debugTx{}, debugTy{}, debugTyaw{}, debugTz{NAN};
    int debugEnemy{-1}, debugKill{-1};
    void* ach{}; bool achDryRun{}; int debugAch{-1};
    void* script{}; bool forceRoot{}; int debugScriptNum{-1};
    bool (*remoteTest)(const void*){}; unsigned char* (*localActor)(){}; void* consume{}; int hudKind{}; unsigned hudLogged{}; bool hudTried{}; SinkFn sinkOrig[12]{};
    // Клиент: шары здоровья/патронов своего игрока берёт хост (ReqTouch). healthTouch/ammoTouch — оригиналы OnTouch; pickupAsked — номер шара ->
    // тик последнего запроса (повтор не чаще раза в 30 тиков, отклик подбора только на свой запрос).
    void* healthTouch{}; void* ammoTouch{}; std::unordered_map<int, std::uint64_t> pickupAsked;
    unsigned askLogged{}, takeLogged{};
    // Попадания игрока клиента по врагам хоста (ReqHit): очередь на отправку; хост — флаг «урон по запросу клиента», счётчики.
    struct Hit { int id{}; std::uint16_t amount{}; std::uint8_t kind{}; };
    std::array<Hit, 64> hitQueue{}; std::size_t hitHead{}, hitCount{}; bool clientHit{};
    unsigned hitLogged{}, hitAppliedLogged{}; std::uint64_t remoteHitsMuted{}, hitsSent{}; unsigned capLogged{};
    // Урон окружения своему игроку клиента (утопление, лава, падение: Damage без источника) — решает клиент (ReqSelfDamage); хост: флаг применения.
    std::array<Hit, 32> selfQueue{}; std::size_t selfHead{}, selfCount{}; bool selfDamage{}, replicaKill{}; unsigned selfLogged{}; std::uint64_t remoteSelfMuted{};
    // Скарабеи (чекпоинты): каждый игрок — свой. Своё касание: номер скарабея карты в очередь (хост — для себя, клиент — хосту ReqTouch).
    void* checkpointTouch{}; int lastCheckpoint{-1}; std::array<int, 8> cpQueue{}; std::size_t cpHead{}, cpCount{};
    // Этап 2: касания своего игрока у клиента (ReqTouch) — одна очередь для всех видов; повтор того же актора не чаще раза в 30 тиков.
    std::array<Touch, 32> touchQueue{}; std::size_t touchHead{}, touchCount{}; std::unordered_map<std::uint64_t, std::uint64_t> touchAsked;
    unsigned touchLogged{}, touchAppliedLogged{}; void* weaponTouch{}; void* mapTouch{}; bool mapRevealPending{};
    std::array<ScriptCall, 16> scriptQueue{}; std::size_t scriptHead{}, scriptCount{};
    std::array<int, 32> breakQueue{}; std::size_t breakHead{}, breakCount{}; std::unordered_map<int, std::uint64_t> brokenSeen; unsigned breakLogged{};
    std::array<bool, 256> sceneDone{}, sceneSubstituted{}; int debugBreak{-1}; // сюжетные сцены, уже сыгранные в этом мире (отсюда или реплицированные)
    std::array<std::uint64_t, 256> scriptTick{}; // тик последнего запуска каждого номера здесь (для защиты от двойного запуска)
    std::uint32_t achLocal{}, achSeen{}; // локальные, ещё не отправленные / уже виденные за прохождение (отправлено или получено)
    // Звуки своего игрока (см. EvSound): перехват PlaySound / зацикленного / остановки, очередь на отправку, повтор чужого звука без эха.
    void* playSound{}; void* playLoop{}; void* stopLoop{}; bool soundReplay{}; unsigned soundUnknownLogged{}, soundsSent{};
    std::array<std::uint32_t, 32> soundQueue{}; std::size_t soundHead{}, soundCount{};
    std::array<std::uint64_t, 64> soundLastTick{}; // по номеру звука: тик последней отправки (взмахи мачете и очереди М60 не забивают сеть)
    // Хост: враги карты, пропавшие из мира (EvEnemyGone), и подобранные шары карты (EvPickup).
    std::array<int, 64> goneQueue{}; std::size_t goneHead{}, goneCount{};
    std::array<int, 64> pickupQueue{}; std::size_t pickupHead{}, pickupCount{};
    std::unordered_map<int, std::uint64_t> enemySeen; // номер врага карты -> номер сбора, в котором он был в мире
    std::unordered_map<std::uint32_t, std::uint64_t> enemyHostSeen; // клиент: номер врага карты -> тик последнего снимка хоста с ним (сверка)
    std::uint64_t enemyRound{};
    // Смерть врага у хоста (EvEnemyDeath): очередь хоста; клиент — когда пришла смерть врага с этим номером (устаревший снимок, отправленный до
    // смерти, не должен его «оживить») и сколько чужого урона по отражениям не ушло хосту.
    struct Death { int id{}; bool extreme{}; };
    struct Hurt { int id{}; unsigned origin{}; };
    std::array<Hurt, 64> hurtQueue{}; std::size_t hurtHead{}, hurtCount{}; unsigned hitOrigin{}, hurtLogged{}, hurtAppliedLogged{};
    std::unordered_map<int, std::uint64_t> hurtAt;
    std::unordered_map<int, int> breakRetry;
    void* levelWindow{}; unsigned long long windowSkips{}, windowPasses{}; unsigned windowLogged{}; bool windowWorldPass{}; // client: resent breaks that did not take yet -> attempts
    std::array<Death, 64> deathQueue{}; std::size_t deathHead{}, deathCount{}; unsigned deathLogged{}, deathAppliedLogged{};
    std::unordered_map<std::uint32_t, std::uint64_t> enemyDeadAt; std::uint64_t foreignHitsDropped{};
    // Ловушки карты (kexFireballSpawner): перехват выстрела и тик последнего выстрела каждой (по номеру актора карты) — см. hookSpawnerFire.
    void* spawnerFire{}; std::unordered_map<int, std::uint64_t> spawnerFired; std::uint64_t spawnerSkipped{}; bool trapNoLimit{};
    int trapDebugId{-1}; unsigned trapDebugShots{}, trapDebugSkips{}; // test (debugTrapThrash): shots and skipped shots of the trap under test
    // Лифт «встань и жди» (класс Lift): пересылается, когда он здесь поехал (см. trackMovers). Двери: слежение за ходом потолка (обратный ход).
    struct PendingLift { int sector{-1}; std::uint8_t type{}; float floor{}; std::uint64_t since{}; void* mover{}; };
    std::array<PendingLift, 16> lifts{};
    struct DoorTrack { std::uint8_t type{}; float ceiling{}; bool falling{}; std::uint64_t reversed{}; };
    std::unordered_map<int, DoorTrack> doors;          // сектор -> дверь, которая сейчас движется здесь
    struct Reopen { std::uint8_t type{}; std::uint64_t deadline{}; };
    std::unordered_map<int, Reopen> reopen;            // клиент: сектор -> открыть снова, как только закроется
    // Рычаги (EvSwitch / EvSwitchReset / ReqSwitch), лазерные ловушки (EvLaser) и платформы (снимок мира, тип 4).
    void* useSwitch{}; void* remoteTrigger{}; void* resetSwitch{}; void* laserTick{};
    void* laserTrigger{}; void* laserDeactivate{};
    bool switchReplay{}, resetReplay{}, localSwitchTrigger{};
    std::array<SwitchOp, 64> switchOpQueue{}; std::size_t switchOpHead{}, switchOpCount{};
    unsigned resetSuppressedLogged{};
    struct LaserTrack { int id{}; int tag{}; bool active{}; };
    std::vector<LaserTrack> lasers;
    std::array<Laser, 128> laserQueue{}; std::size_t laserHead{}, laserCount{};
    std::unordered_map<int, std::uint64_t> laserGrace; // клиент: tag -> тик локального нажатия или reliable EvLaser (защита от запоздавшего UDP-снимка)
    struct FloorEvent { int sector{}; int type{}; };
    std::vector<int> floatSectors, padSectors;
    std::vector<FloorEvent> floorEvents;
    std::unordered_map<int, float> floorOrigZ;         // клиент: исходная высота пола type 23/25 при загрузке карты (до applySectors)
    std::unordered_map<int, std::uint64_t> floorGrace; // клиент: sector -> тик локального запуска/переключения пола (защита от UDP-снимка)
    bool platformsScanned{};
    // Full health / full ammo of the map (host): map actor number, its type and the respawn-clock tick when it comes back (tickRespawns).
    struct Respawn { int id{}; std::int16_t type{}; std::uint64_t due{}; };
    std::vector<Respawn> respawns; std::uint64_t respawnClock{}; unsigned respawnLogged{};
    std::array<int, 32> backQueue{}; std::size_t backHead{}, backCount{};
    // Team items (ankh, team doll, transmitter): taken here, to be given to everyone (host) / original OnTouch of the hooked classes (index = class).
    std::array<TeamItem, 32> teamQueue{}; std::size_t teamHead{}, teamCount{}; unsigned teamLogged{};
    void* teamTouch[4]{};
    // Kills (host): slot of the player whose hit killed an enemy.
    std::array<std::uint8_t, 64> killQueue{}; std::size_t killHead{}, killCount{}; unsigned killLogged{};
} s;

template <class T> T read(const void* p, std::size_t off = 0) { return *reinterpret_cast<const T*>(static_cast<const Byte*>(p) + off); }
bool thread() { return GetCurrentThreadId() == s.tid; }
void note(const char* event, const char* fmt, ...);
void watchSector(int sector) {
    for (auto& w : s.watch) if (w.left == 0) { w.sector = sector; w.left = 10; return; }
}

int classIndex(const char* name) {
    for (std::size_t i = 0; i < ClassRva.size(); ++i)
        if (name == reinterpret_cast<const char*>(s.base + ClassRva[i])) return static_cast<int>(i);
    for (std::size_t i = 0; i < ClassRva.size(); ++i) // другая копия строки: сравнить по содержимому
        if (name && std::strcmp(name, reinterpret_cast<const char*>(s.base + ClassRva[i])) == 0) return static_cast<int>(i);
    return -1;
}
std::uint64_t sectorCount() { return read<std::uint64_t>(s.base, SectorCountRva); }
Byte* sectorAt(std::int64_t i) {
    auto* all = read<Byte*>(s.base, SectorsPtrRva);
    if (!all || i < 0 || static_cast<std::uint64_t>(i) >= sectorCount() || sectorCount() > 8192) return nullptr;
    return all + static_cast<std::size_t>(i) * SectorStride;
}

constexpr int ClassDoor = 0, ClassLift = 1, ClassLiftImmediate = 2, ClassFloor = 3; // индексы ClassName
// Двери «открыть — подождать — закрыть» (обычная 1, рычажная со сбросом 2, с ключами 3..6) идут обратно вверх, если закрываются на ком-то
// (CheckActorHeight: твёрдый актор под дверью). У хоста под дверью бывает сам хост и тела клиентов; у клиента другие игроки — прокси, на которых
// дверь не реагирует: у клиента дверь закрывалась, у хоста оставалась открытой ещё на цикл. Двери 7 (навсегда открыть), 8/9 (навсегда закрыть) — не трогаем.
bool reversibleDoor(int type) { return type == 1 || type == 2 || (type >= 3 && type <= 6); }
void pollLasers();
void trackDoor(int cls, int type, int sector) {
    if (cls != ClassDoor || !reversibleDoor(type)) return;
    s.doors[sector] = {static_cast<std::uint8_t>(type), probe(sector).ceilingD, false, 0};
}
void queueMover(const Mover& m) { if (s.count < QueueCap) s.movers[(s.head + s.count++) % QueueCap] = m; }
// Здесь стоит свой «ждущий» лифт (сюда вставал и сошёл свой игрок), а у другого игрока этот лифт уже поехал: его LiftImmediate здесь отвергнут
// (сектор занят) и лифты разошлись бы. Запустить свой так же, как сам движок, когда на лифте 2 с постоял игрок (0x1d212e: state +0xf0 = bDirection
// +0xd8 ? 1 : 2, задержка +0xec = 0). Только свой проверенный объект kexSlaveMoverLift (vtable 0x52bc18) этого сектора в состоянии ожидания (0).
constexpr std::uint32_t LiftVtable = 0x52bc18;
bool startIdleLift(int sector) {
    for (auto& l : s.lifts) {
        if (l.sector != sector || !l.mover) continue;
        auto* mv = static_cast<Byte*>(l.mover); auto* sec = sectorAt(sector);
        l.sector = -1;
        if (!sec || !(read<Byte>(sec, 0x14) & 4) || read<Byte*>(mv) != s.base + LiftVtable || read<Byte*>(mv, 0xc0) != sec || read<Byte>(mv, 0x40) || read<int>(mv, 0xf0) != 0) return false;
        *reinterpret_cast<int*>(mv + 0xf0) = read<Byte>(mv, 0xd8) ? 1 : 2;
        *reinterpret_cast<float*>(mv + 0xec) = 0.0f;
        note("world_lift_started_by_peer", "\"sector\":%d,\"type\":%u", sector, l.type);
        return true;
    }
    return false;
}
// Каждый тик активного мира: лифты, которые здесь поехали (уходят как LiftImmediate); двери, пошедшие обратно (хост сообщает клиентам);
// у клиента — двери, которые хост открыл снова: открыть, как только здесь закроются; у хоста — лазерные ловушки, сменившие состояние.
void trackMovers() {
    for (auto& l : s.lifts) {
        if (l.sector < 0) continue;
        const auto p = probe(l.sector);
        if (!p.valid || !(p.flags & 4) || s.ticks - l.since > 36000) { l.sector = -1; continue; } // мовер снят, так и не поехав (никто не остался)
        if (std::fabs(p.floorD - l.floor) <= 0.5f) continue;
        queueMover(Mover{static_cast<std::uint8_t>(ClassLiftImmediate), l.type, static_cast<std::int16_t>(l.sector)});
        note("world_lift_started", "\"sector\":%d,\"type\":%u,\"waited_ticks\":%llu,\"sent_as\":\"LiftImmediate\"", l.sector, l.type, s.ticks - l.since);
        l.sector = -1;
    }
    for (auto it = s.doors.begin(); it != s.doors.end();) {
        const auto p = probe(it->first);
        if (!p.valid || !(p.flags & 4)) { it = s.doors.erase(it); continue; } // дверь закончила цикл
        auto& d = it->second;
        if (p.ceilingD < d.ceiling - 0.5f) d.falling = true;
        else if (p.ceilingD > d.ceiling + 0.5f && d.falling) {
            d.falling = false; d.reversed = s.ticks;
            if (!s.client) queueMover(Mover{static_cast<std::uint8_t>(ClassDoor), d.type, static_cast<std::int16_t>(it->first), true});
            note("world_door_reversed", "\"sector\":%d,\"type\":%u,\"sent\":%s", it->first, d.type, s.client ? "false" : "true");
        }
        d.ceiling = p.ceilingD;
        ++it;
    }
    for (auto it = s.reopen.begin(); it != s.reopen.end();) {
        const auto d = s.doors.find(it->first);
        if (s.ticks > it->second.deadline || (d != s.doors.end() && !d->second.falling)) { it = s.reopen.erase(it); continue; } // здесь пошла вверх сама
        auto* sec = sectorAt(it->first);
        if (sec && !(read<Byte>(sec, 0x14) & 4)) {
            const Mover m{static_cast<std::uint8_t>(ClassDoor), it->second.type, static_cast<std::int16_t>(it->first)};
            it = s.reopen.erase(it);
            note("world_door_reopened", "\"sector\":%d,\"type\":%u", m.sector, m.type);
            applyMover(m);
            continue;
        }
        ++it;
    }
    if (!s.client) pollLasers();
}
// ---- Рычаги и лазерные ловушки.
// UseWallSwitch(face, ev, point) 0x1bd1b0: полигоны грани с текстурой «выключен» (байт ev+7) получают «включён» (ev+6) — при нулевой
// точке все, иначе только у места нажатия; если что-то сменилось, SendRemoteTrigger(sector, ev) 0x1bdd00 и true.
// ResetWallSwitchFromTag(tag) 0x1bd6b0: возвращает текстуру рычагов (200..203) этого тега в «выключен» (таймерные лазеры/двери/площадки) и
// переключает напольные плиты type 23.
// kexSlaveLaserBeam (vtable 0x52d9a8): +0x180 mapActorId, +0x1b8 bActive, +0x1bc timer (300.0f при params==-1, шаг -0.5/тик).
constexpr std::uint32_t UseSwitchRva = 0x1bd1b0, ResetSwitchRva = 0x1bd6b0, RemoteTriggerRva = 0x1bdd00,
    LaserTickRva = 0x1e7d00, LaserTriggerRva = 0x1e8100, LaserDeactivateRva = 0x1e81b0,
    LaserDisableRva = 0x1e8e10, LaserEnableRva = 0x1e8ed0, LaserVtable = 0x52d9a8, FloorMoverVtable = 0x52bca8,
    FacesRva = 0xa45980, FaceCountRva = 0xa45988, PolysRva = 0xa45998, PolyCountRva = 0xa459a0, PolyStride = 0x20,
    EventsRva = 0xa459c8, EventCountRva = 0xa459d0, FaceStride = 0x108,
    MapActorsRva = 0xa459e0, MapActorCountRva = 0xa459e8, MapActorStride = 20;
constexpr std::array<Byte, 16> UseSwitchPrefix{0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x53, 0x10, 0x53, 0x55, 0x56, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
constexpr std::array<Byte, 16> ResetSwitchPrefix{0x48, 0x8b, 0xc4, 0x89, 0x48, 0x08, 0x53, 0x41, 0x54, 0x48, 0x83, 0xec, 0x68, 0x45, 0x33, 0xe4};
constexpr std::array<Byte, 16> RemoteTriggerPrefix{0x40, 0x53, 0x55, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x1d};
constexpr std::array<Byte, 16> LaserTickPrefix{0x40, 0x53, 0x55, 0x57, 0x48, 0x81, 0xec, 0x90, 0x00, 0x00, 0x00, 0x80, 0xb9, 0xb8, 0x01, 0x00};
constexpr std::array<Byte, 16> LaserTriggerPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x63, 0xb9, 0x80, 0x01, 0x00};
constexpr std::array<Byte, 16> LaserDeactivatePrefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x80, 0xb9, 0xb8, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8b, 0xd9};
constexpr std::array<Byte, 16> LaserDisablePrefix{0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x48, 0x83, 0xec, 0x20, 0xc6, 0x81, 0xb8, 0x01, 0x00, 0x00};
constexpr std::array<Byte, 16> LaserEnablePrefix{0x48, 0x89, 0x5c, 0x24, 0x18, 0x55, 0x48, 0x83, 0xec, 0x20, 0xc6, 0x81, 0xb8, 0x01, 0x00, 0x00};
using UseSwitchFn = std::uint8_t(__fastcall*)(void*, void*, const float*);
Byte* sectorThinker(int i, std::uint32_t vtable);
void noteSectorMoved(int sector);
int faceIndex(const void* face) {
    auto* faces = read<Byte*>(s.base, FacesRva); const auto n = read<std::uint64_t>(s.base, FaceCountRva);
    const auto off = static_cast<const Byte*>(face) - faces;
    return faces && face && off >= 0 && off % FaceStride == 0 && static_cast<std::uint64_t>(off / FaceStride) < n && n < 200000 ? static_cast<int>(off / FaceStride) : -1;
}
int eventIndex(const void* ev) {
    auto* evs = read<Byte*>(s.base, EventsRva); const auto n = read<std::uint64_t>(s.base, EventCountRva);
    const auto off = static_cast<const Byte*>(ev) - evs;
    return evs && ev && off >= 0 && off % 8 == 0 && static_cast<std::uint64_t>(off / 8) < n && n < 20000 ? static_cast<int>(off / 8) : -1;
}
int eventTag(int evIdx) {
    auto* evs = read<Byte*>(s.base, EventsRva); const auto n = read<std::uint64_t>(s.base, EventCountRva);
    if (!evs || evIdx < 0 || static_cast<std::uint64_t>(evIdx) >= n || n >= 20000) return -1;
    return read<std::int16_t>(evs + static_cast<std::size_t>(evIdx) * 8 + 4);
}
// Exact read-only mirror of ResetWallSwitchFromTag (0x1401bd6b0) state: wall-switch polygons currently onTex (200..203)
// plus active type 23 kexSlaveMoverFloor thinkers (+0xdc). Standing in a type 50 walk-over sector calls
// ResetWallSwitchFromTag(tag+1) at 60..240 Hz even when nothing is ON or no switch/plate has that tag; comparing
// pre/post state ensures EvSwitchReset is broadcast only when something actually transitioned.
struct ResetTagState {
    unsigned onPolys{};
    std::array<std::pair<int, int>, 16> floors{};
    std::size_t floorCount{};
};
ResetTagState captureResetTagState(int tag) {
    ResetTagState st;
    if (tag < 0) return st;
    auto* evs = read<Byte*>(s.base, EventsRva); const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
    auto* faces = read<Byte*>(s.base, FacesRva); const auto nFaces = read<std::uint64_t>(s.base, FaceCountRva);
    auto* polys = read<Byte*>(s.base, PolysRva); const auto nPolys = read<std::uint64_t>(s.base, PolyCountRva);
    if (!evs || nEv >= 20000) return st;
    for (std::uint64_t i = 0; i < nEv; ++i) {
        const Byte* ev = evs + i * 8;
        if (read<std::int16_t>(ev, 4) != tag) continue;
        const int type = read<std::int16_t>(ev);
        const int secIdx = read<std::int16_t>(ev, 2);
        if (type >= 200 && type <= 203) {
            const std::uint8_t onTex = read<std::uint8_t>(ev, 6), offTex = read<std::uint8_t>(ev, 7);
            auto* sec = (faces && polys && nFaces < 200000 && nPolys < 500000 && onTex != offTex) ? sectorAt(secIdx) : nullptr;
            if (!sec) continue;
            const unsigned fStart = read<std::uint16_t>(sec), fEnd = static_cast<unsigned>(read<std::uint16_t>(sec, 2)) + 3u;
            for (unsigned f = fStart; f < fEnd && static_cast<std::uint64_t>(f) < nFaces; ++f) {
                const Byte* face = faces + static_cast<std::size_t>(f) * FaceStride;
                if (static_cast<std::uint64_t>(read<std::int16_t>(face, 0x20)) != i) continue;
                const int pStart = read<std::int16_t>(face), pEnd = read<std::int16_t>(face, 2);
                if (pStart < 0 || pStart > pEnd) continue;
                for (int p = pStart; p <= pEnd && static_cast<std::uint64_t>(p) < nPolys; ++p) {
                    if (read<std::uint16_t>(polys + static_cast<std::size_t>(p) * PolyStride + 0xc) == onTex) ++st.onPolys;
                }
            }
        } else if (type == 23 && secIdx >= 0 && st.floorCount < st.floors.size()) {
            if (auto* fm = sectorThinker(secIdx, FloorMoverVtable)) {
                st.floors[st.floorCount++] = {secIdx, read<int>(fm, 0xdc)};
            }
        }
    }
    return st;
}
std::uint8_t __fastcall hookUseSwitch(void* face, void* ev, const float* point) {
    const bool localPress = thread() && s.installed && !s.switchReplay && (!s.client || s.active);
    const bool prevLocalTrigger = s.localSwitchTrigger;
    if (localPress && s.client) s.localSwitchTrigger = true;
    const auto r = reinterpret_cast<UseSwitchFn>(s.useSwitch)(face, ev, point);
    s.localSwitchTrigger = prevLocalTrigger;
    if (r && localPress) {
        // 52 switch faces across the campaign split one switch quad into 2..5 polygons. A hitPoint press flips only the
        // hit sub-poly(s), leaving siblings offTex so a follow-up ReqSwitch(zero) would re-fire SendRemoteTrigger. Flip
        // remaining sibling sub-polygons of this same face cleanly through the engine with SendRemoteTrigger suppressed.
        if (s.remoteTrigger && point && (point[0] != 0.0f || point[1] != 0.0f || point[2] != 0.0f)) {
            static const float zero[3]{};
            const bool wasReplay = s.switchReplay;
            s.switchReplay = true;
            reinterpret_cast<UseSwitchFn>(s.useSwitch)(face, ev, zero);
            s.switchReplay = wasReplay;
        }
        const int f = faceIndex(face), e = eventIndex(ev);
        if (f >= 0 && e >= 0) {
            if (s.switchOpCount < s.switchOpQueue.size())
                s.switchOpQueue[(s.switchOpHead + s.switchOpCount++) % s.switchOpQueue.size()] = SwitchOp{false, f, e};
            const int tag = eventTag(e);
            if (s.client && tag >= 0) {
                s.laserGrace[tag] = s.ticks;
                if (tag > 0) s.laserGrace[tag - 1] = s.ticks;
                auto* evs = read<Byte*>(s.base, EventsRva);
                const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
                for (std::uint64_t i = 0; evs && i < nEv && nEv < 20000; ++i) {
                    const Byte* other = evs + i * 8;
                    const int oType = read<std::int16_t>(other);
                    const int oSec = read<std::int16_t>(other, 2);
                    const int oTag = read<std::int16_t>(other, 4);
                    if ((oType == 25 && oTag == tag) || (oType == 23 && oTag + 1 == tag))
                        s.floorGrace[oSec] = s.ticks;
                }
            }
            note("world_switch_local", "\"face\":%d,\"ev\":%d,\"tag\":%d,\"role\":\"%s\"", f, e, tag, s.client ? "client" : "host");
        }
    }
    return r;
}
void __fastcall hookResetSwitch(int tag) {
    if (thread() && s.installed && s.client && s.active && !s.resetReplay) {
        if (tag >= 0) {
            const auto st = captureResetTagState(tag);
            if ((st.onPolys > 0 || st.floorCount > 0) && (++s.resetSuppressedLogged <= 30 || s.resetSuppressedLogged % 600 == 0)) {
                note("world_switch_reset_suppressed", "\"tag\":%d,\"on_polys\":%u,\"floors\":%zu,\"count\":%u", tag, st.onPolys, st.floorCount, s.resetSuppressedLogged);
            }
        }
        return; // Хост авторитетен для ResetWallSwitchFromTag (исключает ранний сброс и двойной toggle плит type 23)
    }
    const bool trackHost = thread() && s.installed && !s.client && !s.resetReplay && tag >= 0;
    const ResetTagState before = trackHost ? captureResetTagState(tag) : ResetTagState{};
    reinterpret_cast<void(__fastcall*)(int)>(s.resetSwitch)(tag);
    if (trackHost) {
        const ResetTagState after = captureResetTagState(tag);
        const bool polysChanged = after.onPolys < before.onPolys;
        bool floorsChanged = before.floorCount != after.floorCount;
        for (std::size_t i = 0; !floorsChanged && i < before.floorCount; ++i)
            if (before.floors[i] != after.floors[i]) floorsChanged = true;
        if ((polysChanged || floorsChanged) && s.switchOpCount < s.switchOpQueue.size()) {
            s.switchOpQueue[(s.switchOpHead + s.switchOpCount++) % s.switchOpQueue.size()] = SwitchOp{true, -1, tag};
            note("world_switch_reset", "\"tag\":%d,\"polys_reset\":%u,\"floors_changed\":%s", tag,
                polysChanged ? before.onPolys - after.onPolys : 0u, floorsChanged ? "true" : "false");
        }
    }
}
void __fastcall hookRemoteTrigger(void* sector, void* ev) {
    if (thread() && s.installed) {
        if (s.switchReplay) return; // повтор чужого рычага: только текстура, его двери/лифты/лазеры придут своими событиями
        // На клиенте достижение дна напольной плитой type 23 (kexSlaveMoverFloor::Tick 0x1401d1b5e) не должно запускать
        // SendRemoteTrigger повторно: хост сам запускает целевые двери/полы/лазеры и рассылает EvMover/EvLaser.
        // Иначе поздний клиент (Platform kind 4) и обычный повтор EvMover заново открывали уже закрытые двери и слали лишний ReqMover.
        if (s.client && s.active && ev && read<std::int16_t>(ev) == 23) return;
    }
    reinterpret_cast<void(__fastcall*)(void*, void*)>(s.remoteTrigger)(sector, ev);
}
void __fastcall hookLaserTick(void* beam) {
    if (thread() && s.installed && s.client && s.active && beam && read<Byte>(beam, 0x1b8) == 0) {
        const int id = read<int>(beam, 0x180);
        auto* actors = read<Byte*>(s.base, MapActorsRva);
        const auto count = read<std::uint64_t>(s.base, MapActorCountRva);
        if (id >= 0 && actors && static_cast<std::uint64_t>(id) < count && count < 100000 &&
            read<std::int16_t>(actors + static_cast<std::size_t>(id) * MapActorStride + 12) == -1) {
            auto* timer = reinterpret_cast<float*>(static_cast<Byte*>(beam) + 0x1bc);
            // Не даём клиентскому таймеру дойти до <=0 (и не попадаем в (int)timer % 16 == 0, чтобы не спамить звуком/светом): ждём хоста.
            if (std::isfinite(*timer) && *timer <= 1.5f) *timer = 2.0f;
        }
    }
    reinterpret_cast<void(__fastcall*)(void*)>(s.laserTick)(beam);
}
void __fastcall hookLaserTrigger(void* beam, void* instigator) {
    // На клиенте состояние лазеров ведёт хост (EvLaser + снимок платформ); локальные триггеры от секторов type 50
    // или напольных плит type 23 не должны перебивать хоста. Исключение — прямое нажатие рычага игроком клиента.
    if (thread() && s.installed && s.client && s.active && !s.localSwitchTrigger) return;
    reinterpret_cast<void(__fastcall*)(void*, void*)>(s.laserTrigger)(beam, instigator);
}
void __fastcall hookLaserDeactivate(void* beam) {
    if (thread() && s.installed && s.client && s.active && !s.localSwitchTrigger) return;
    reinterpret_cast<void(__fastcall*)(void*)>(s.laserDeactivate)(beam);
}
// ---- Платформы. Механизм сектора: sector+0x60 -> узел -> +0x28 объект (SetupFloatingPlatforms 0x1cb8df); объект +0x10 = тот же узел, +0xc0 = сектор.
constexpr std::uint32_t FloatingVtable = 0x52baf8, DropPadVtable = 0x52bbd0, ToggleFloorRva = 0x1d1e70;
constexpr std::array<Byte, 16> ToggleFloorPrefix{0x4c, 0x8b, 0x81, 0xc0, 0x00, 0x00, 0x00, 0x4d, 0x85, 0xc0, 0x74, 0x5d, 0x49, 0x83, 0x78, 0x60};
bool toggleFloorProfileOk() {
    static bool checked = false, ok = false;
    if (!checked) {
        checked = true;
        ok = std::equal(ToggleFloorPrefix.begin(), ToggleFloorPrefix.end(), s.base + ToggleFloorRva);
        if (!ok) note("world_profile_mismatch", "\"site\":\"toggle_floor\"");
    }
    return ok;
}
Byte* sectorThinker(int i, std::uint32_t vtable) {
    auto* sec = sectorAt(i);
    auto* node = sec ? read<Byte*>(sec, 0x60) : nullptr;
    auto* obj = node ? read<Byte*>(node, 0x28) : nullptr;
    if (!obj || read<Byte*>(obj) != s.base + vtable || read<Byte*>(obj, 0x10) != node || read<Byte>(obj, 0x40) || read<Byte*>(obj, 0xc0) != sec) return nullptr;
    return obj;
}
// Площадка: запуск и подъём — те же записи, что делает движок (запуск: тик площадки 0x1d271d, когда на ней стоит Puppet; подъём: TriggerEvent
// 0x1bdc56, тип 48, только из состояния 2). Состояния +0xf0: 0 ждёт, 4 отсчёт, 1 падает, 2 внизу, 3 поднимается.
void padMove(Byte* pad, int state, int heightOffset) {
    auto* linked = read<Byte*>(pad, 0xe8); auto* face = linked ? read<Byte*>(linked, 0x70) : nullptr; auto* sec = read<Byte*>(pad, 0xc0);
    if (!face || !sec) return;
    const float base = read<float>(face, 0x18);
    *reinterpret_cast<float*>(pad + 0xd0) = base; *reinterpret_cast<float*>(pad + 0xd8) = base;
    *reinterpret_cast<std::uint64_t*>(pad + 0xdc) = 0; // задержка +0xdc и ускорение +0xe0
    *reinterpret_cast<float*>(pad + 0xd4) = static_cast<float>(read<std::int16_t>(linked, heightOffset));
    *reinterpret_cast<int*>(pad + 0xf0) = state;
    *reinterpret_cast<std::uint16_t*>(sec + 0x14) = static_cast<std::uint16_t>(read<std::uint16_t>(sec, 0x14) | 4);
}
void* __fastcall hookSpawn(void* self, const char* name, int type, int sector) {
    void* result = s.spawn(self, name, type, sector);
    if (!thread() || !s.installed) return result;
    const int cls = result && name ? classIndex(name) : -1;
    if (!s.client && !s.replaying && cls >= 0 && sector >= 0 && sector <= 32767) noteSectorMoved(sector);
    if (s.active && !s.replaying && cls >= 0 && type >= 0 && type <= 255 && sector >= 0 && sector <= 32767) {
        ++s.localMovers;
        watchSector(sector);
        trackDoor(cls, type, sector);
        if (s.client && cls == ClassFloor) s.floorGrace[sector] = s.ticks;
        if (cls == ClassLift) {
            // «Встань и жди»: лифт трогается, только когда на нём 2 с стоит Puppet. У получателя другой игрок — прокси, не Puppet, и такой лифт там
            // стоял бы вечно. Поэтому он уходит, когда здесь поехал, и как LiftImmediate (тот же тип, едет сразу) — см. trackMovers.
            for (auto& l : s.lifts) if (l.sector < 0 || l.sector == sector) { l = {sector, static_cast<std::uint8_t>(type), probe(sector).floorD, s.ticks, result}; break; }
            note("world_mover_local", "\"class\":\"%s\",\"type\":%d,\"sector\":%d,\"deferred\":\"until_it_moves\"", ClassName[cls], type, sector);
            return result;
        }
        if (s.count < QueueCap) {
            s.movers[(s.head + s.count++) % QueueCap] = Mover{static_cast<std::uint8_t>(cls), static_cast<std::uint8_t>(type), static_cast<std::int16_t>(sector)};
        }
        note("world_mover_local", "\"class\":\"%s\",\"type\":%d,\"sector\":%d,\"queued\":%zu", ClassName[cls], type, sector, s.count);
    } else if (!s.replaying && result) {
        note("world_mover_ignored", "\"class\":\"%s\",\"type\":%d,\"sector\":%d,\"active\":%s", name ? name : "?", type, sector, s.active ? "true" : "false");
    }
    return result;
}

int animOffset(const Byte* a) { // смещение поля дефиниции, на которое указывает текущая анимация (как в collectEnemies)
    const auto* def = read<Byte*>(a, 0x170); const auto* anim = read<Byte*>(a, 0x108);
    for (unsigned off = 0x80; off <= 0x200 && anim && def; off += 8) if (read<Byte*>(def, off) == anim) return static_cast<int>(off);
    return -1;
}
bool replicaOn() { return s.installed && s.client && s.active && s.ticks - s.lastEnemyTick < 90; }
// Метка отражения порождённого актора хоста в Actor+0x180 (шары, враги из ваз): 0x60000000 | номер хоста (см. applyDynamic).
constexpr std::uint32_t SphereMirrorTag = 0x60000000u;
// Номер врага на проводе: номер актора карты (+0x180) или метка отражения порождённого врага хоста; -1 — враг, которого у хоста нет.
int enemyWireId(const void* a) {
    const int id = read<int>(a, 0x180);
    if (id >= 0 && id < 100000) return id;
    if ((static_cast<std::uint32_t>(id) & 0xff000000u) == SphereMirrorTag) return id;
    return -1;
}
// Владелец снаряда (кто его выпустил): Actor+0x148 — узел владельца (узел +0x28 = актор), счётчик ссылок узла +0x40. Так его ставит сам движок
// (ловушка 0x1e7c51; SpawnProjectile 0x1a1530 и SetTarget 0x1a17c0 — ими стреляют скрипты врагов и оружия игрока), читают реакция ИИ на урон
// (0x19514e) и проверка столкновений (0x1a7572: владельца снаряд не задевает); снимает kexActor::Spawn при следующем использовании объекта
// (0x1a03de). Поле +0x28 — цель объекта (за кем гонится ИИ): раньше владельца искали только в нём.
constexpr std::size_t OwnerNodeOffset = 0x148, TargetNodeOffset = 0x28;
constexpr std::uint32_t ProjMirrorTag = 0x70000000u; // метка отражения снаряда хоста в Actor+0x180 (см. applyProjectiles)
bool isPuppet(const void* actor);
std::uint32_t hostDynamicId(const Byte* actor); // хост: номер порождённого актора на проводе (см. collectDynamic); 0xffffffff — нет
void forgetDynamicAlive(std::uint32_t wireId);  // клиент: порождённый враг хоста с этим номером на проводе больше не «жив у хоста» (сверка)
Byte* actorByNode(void* holder, std::size_t offset) {
    __try {
        auto* node = read<Byte*>(holder, offset);
        auto* owner = node ? read<Byte*>(node, 0x28) : nullptr;
        return owner && read<Byte*>(owner, 0x10) == node ? owner : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
Byte* ownerOf(void* projectile) { return actorByNode(projectile, OwnerNodeOffset); }
// Хост: урон, нанесённый телом игрока-клиента (Puppet) или его снарядом (владелец +0x148; прежняя проверка по +0x28 оставлена).
bool remoteOwned(void* instigator) {
    if (!instigator || !s.remoteTest) return false;
    if (s.remoteTest(instigator)) return true;
    if (isPuppet(instigator)) return false;
    auto* owner = ownerOf(instigator);
    if (owner && s.remoteTest(owner)) return true;
    owner = actorByNode(instigator, TargetNodeOffset);
    return owner && s.remoteTest(owner);
}
// Клиент: урон нанёс СВОЙ игрок — сам (мачете, пистолет, М60) или его снаряд (пламя, бомба, кобра, кольцо).
bool ownInstigator(void* instigator) {
    if (!instigator || !s.ownActor) return false;
    return instigator == s.ownActor || ownerOf(instigator) == s.ownActor || actorByNode(instigator, TargetNodeOffset) == s.ownActor;
}
// Клиент: урон по отражению врага нанесло то, что считает сам хост, — другой враг, отражение снаряда хоста (метка в +0x180) или снаряд,
// владелец которого враг. Только то, что опознано наверняка: всё прочее (взрыв, Fx без владельца) уходит хосту, как раньше, — иначе оружие
// игрока, чей урон идёт не от него самого, перестало бы ранить врагов.
bool enemyOriginated(void* instigator) {
    if (!instigator) return false;
    __try {
        if (read<Byte*>(instigator) == s.base + AiVtable) return true;
        if ((static_cast<std::uint32_t>(read<int>(instigator, 0x180)) & 0xff000000u) == ProjMirrorTag) return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    auto* owner = ownerOf(instigator);
    return owner && read<Byte*>(owner) == s.base + AiVtable;
}
// Клиент: вместо ИИ - базовый тик актора (анимация, физика), без решений, атак и урона; хост присылает остальное.
void __fastcall hookAiTick(void* actor) {
    if (!thread() || !replicaOn()) { reinterpret_cast<void(__fastcall*)(void*)>(s.aiTick)(actor); return; }
    reinterpret_cast<void(__fastcall*)(void*)>(s.base + ActorTickRva)(actor);
}
// Реакция ИИ на урон (смерть, смена цели): на клиенте решает только хост.
void __fastcall hookAiDamage(void* actor, void* instigator) {
    if (thread() && replicaOn()) return;
    reinterpret_cast<void(__fastcall*)(void*, void*)>(s.aiDamage)(actor, instigator);
}

// Клиент: здоровье своего игрока решает хост (P2 там получает урон от настоящего ИИ). Локальный урон по своему актору — ловушки,
// лишние попадания — глушим, иначе клиент мог бы умереть, пока хост считает его живым. Урон хоста идёт через applyHostHealth.
bool isPuppet(const void* actor) {
    __try { return actor && read<const Byte*>(actor) == s.base + PuppetVtable; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
// Host: an enemy or a breakable (vase, urn, exploding pot ...) of the map took damage and lives on: EvEnemyHurt, at most every 4 ticks each.
void queueHurt(int id, int hp) {
    auto& last = s.hurtAt[id];
    if ((last && s.ticks - last < 4) || s.hurtCount >= s.hurtQueue.size()) return;
    last = s.ticks;
    s.hurtQueue[(s.hurtHead + s.hurtCount++) % s.hurtQueue.size()] = {id, s.hitOrigin};
    if (++s.hurtLogged <= 30) note("world_enemy_hurt", "\"id\":%d,\"origin\":%u,\"hp\":%d", id, s.hitOrigin, hp);
}
// ---- 2026-11-21: team items, full health/ammo that come back, kills ---------------------------------------------------------------------------
// The local player's Player block (P1 of this machine) and its Puppet, read and checked each time (also before the host's own identity is bound).
constexpr std::uint32_t LocalPlayerRva = 0xaf33e0;
Byte* localPuppet() {
    __try {
        auto* player = s.base + LocalPlayerRva; auto* node = read<Byte*>(player, 0xd8); auto* a = node ? read<Byte*>(node, 0x28) : nullptr;
        return a && read<Byte*>(a, 0x10) == node && read<Byte*>(a, 0x1b8) == player && read<Byte*>(a) == s.base + PuppetVtable ? a : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}
// Pickups whose bit a Player keeps (def +0x144 = bit number): vtable, OnTouch (vtable +0x40), the Player field, its width, the number of bits and the
// OnTouch prologue. Ankh, team doll and transmitter are team items; the artifact (last) stays each player's own pickup - the host only keeps the
// bodies of other players off it (see hookTeamTouch).
struct TeamClass { std::uint32_t vtable, touchRva; std::uint8_t kind; std::uint16_t field; std::uint8_t width, bits; std::array<Byte, 16> prefix; };
constexpr std::array<TeamClass, 4> TeamClasses{{
    {0x52c7d0, 0x1d8870, TeamAnkh, 0x86, 2, 5, {0x48, 0x89, 0x5c, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00}},
    {0x52c570, 0x1d8f30, TeamDoll, 0xa4, 4, 31, {0x40, 0x55, 0x41, 0x56, 0x48, 0x83, 0xec, 0x28, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00, 0x00, 0x00}},
    {0x52c608, 0x1d8dc0, TeamQuest, 0x9a, 2, 8, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00}},
    {0x52c900, 0x1d8ac0, TeamNone, 0x90, 4, 6, {0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00}}}};
constexpr unsigned AnkhClass = 0, ArtifactClass = 3;
int teamClassOf(const void* a) {
    __try {
        const auto* vt = read<const Byte*>(a);
        for (unsigned i = 0; i < TeamClasses.size(); ++i) if (vt == s.base + TeamClasses[i].vtable) return static_cast<int>(i);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
int teamClassOfKind(unsigned kind) {
    for (unsigned i = 0; i < TeamClasses.size(); ++i) if (kind != static_cast<unsigned>(TeamNone) && static_cast<unsigned>(TeamClasses[i].kind) == kind) return static_cast<int>(i);
    return -1;
}
// Full health (type 52) and full ammo (51) placed on the map come back 15 s after they were taken; orbs a vase or an enemy drops (spawned during
// play, number -1) do not.
bool respawnType(int type) { return type == 51 || type == 52; }
constexpr std::uint64_t RespawnTicks = 15 * 60; // world ticks (60 Hz)
void queueTeam(const TeamItem& t) {
    if (s.teamCount < s.teamQueue.size()) s.teamQueue[(s.teamHead + s.teamCount++) % s.teamQueue.size()] = t;
}
void scheduleRespawn(int id, std::int16_t type) {
    for (const auto& r : s.respawns) if (r.id == id) return;
    s.respawns.push_back({id, type, s.respawnClock + RespawnTicks});
}
// Host: whose kill is it. A client's hit (ReqHit, applied as the body's damage: clientHit/hitOrigin) is that client's; the host's own player,
// its projectile or explosion (owner node +0x148, target node +0x28) is slot 0's. Another enemy, a trap, an explosion without an owner: nobody.
int killerSlot(void* instigator) {
    if (s.clientHit) return s.hitOrigin >= 1 && s.hitOrigin < 8 ? static_cast<int>(s.hitOrigin) : -1;
    Byte* own = localPuppet();
    if (!instigator || !own) return -1;
    if (instigator == own) return 0;
    if (isPuppet(instigator)) return -1; // another player's body: its own hits come as ReqHit
    __try { if (read<Byte*>(instigator) == s.base + AiVtable) return -1; } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
    return ownerOf(instigator) == own || actorByNode(instigator, TargetNodeOffset) == own ? 0 : -1;
}
void damageBody(void* actor, void* instigator, int kind, short amount);
// Every damage of the engine passes here. On the host an enemy killed by a player's hit is counted for that player (also while the host is
// alone in the level); then the co-op rules below (damageBody) decide what the damage does.
void __fastcall hookDamage(void* actor, void* instigator, int kind, short amount) {
    int killer = -1;
    const bool counted = thread() && s.installed && !s.client && actor && read<Byte*>(actor) == s.base + AiVtable && read<std::int16_t>(actor, 0x17a) > 0;
    if (counted) killer = killerSlot(instigator);
    damageBody(actor, instigator, kind, amount);
    if (counted && killer >= 0 && read<std::int16_t>(actor, 0x17a) <= 0 && s.killCount < s.killQueue.size()) {
        s.killQueue[(s.killHead + s.killCount++) % s.killQueue.size()] = static_cast<std::uint8_t>(killer);
        if (++s.killLogged <= 60) note("world_kill", "\"id\":%d,\"slot\":%d,\"kind\":%d,\"amount\":%d", read<int>(actor, 0x180), killer, kind, static_cast<int>(amount));
    }
}
void damageBody(void* actor, void* instigator, int kind, short amount) {
    // Враги у клиента — отражения хоста. Своё попадание игрок клиента по ним у себя не наносит: локальный урон убивал врага у клиента
    // (Damage 0x1a1370 при здоровье <= 0 сам ставит анимацию смерти, снимает «простреливаемый» 0x20 и зовёт OnDeath), а у хоста тело этого
    // игрока стреляет с задержкой и часто мимо — враг оставался живым у хоста. Попадание уходит хосту (ReqHit), здесь — только вспышка удара.
    if (thread() && s.client && s.installed && s.active && !s.hostDamage && !s.replicaKill && actor && read<Byte*>(actor) == s.base + AiVtable && replicaOn()) {
        const int id = enemyWireId(actor);
        if (id >= 0) {
            // Хосту уходят попадания игрока, а не то, что хост считает сам. Отражение снаряда врага появляется внутри стрелка: синий шар Анубиса
            // «попадал» в самого Анубиса в момент выстрела, клиент сообщал это хосту как попадание своего игрока, и хост снимал Анубису 20
            // здоровья за каждый его собственный выстрел (friend's run 2026-11-12: world_projectile_spawned и world_hit_local в одну и ту же мс).
            // Раньше хосту уходил любой урон по врагу; теперь урон от врага, от отражения снаряда хоста и от снаряда врага — нет.
            if (!ownInstigator(instigator) && enemyOriginated(instigator)) {
                if (++s.foreignHitsDropped % 60 == 1) note("world_foreign_hit_dropped", "\"id\":%d,\"amount\":%d,\"kind\":%d,\"total\":%llu", id, static_cast<int>(amount), kind, s.foreignHitsDropped);
                return;
            }
            if ((read<unsigned>(actor, 0x16c) & 0x20u) && read<std::int16_t>(actor, 0x17a) > 0 && amount > 0) {
                *reinterpret_cast<unsigned*>(static_cast<Byte*>(actor) + 0x16c) |= 0x10u; *reinterpret_cast<int*>(static_cast<Byte*>(actor) + 0x134) = 1;
                if (s.hitCount < s.hitQueue.size()) s.hitQueue[(s.hitHead + s.hitCount++) % s.hitQueue.size()] = {id, static_cast<std::uint16_t>(amount), static_cast<std::uint8_t>(kind & 0xff)};
                if (++s.hitLogged <= 30) note("world_hit_local", "\"id\":%d,\"amount\":%d,\"kind\":%d,\"hp\":%d", id, static_cast<int>(amount), kind, static_cast<int>(read<std::int16_t>(actor, 0x17a)));
            }
            return;
        }
    }
    // Хост: враги получают урон игрока-клиента только по его сообщению (applyHit). Своё тело этого игрока здесь стреляет по позе клиента с
    // задержкой: его попадания (и его снарядов) по врагам не считаются, иначе урон был бы двойным и не таким, как у клиента.
    if (thread() && s.installed && !s.client && s.active && !s.clientHit && actor && read<Byte*>(actor) == s.base + AiVtable && remoteOwned(instigator)) {
        if (++s.remoteHitsMuted % 60 == 1) note("world_remote_hit_muted", "\"kind\":%d,\"amount\":%d,\"total\":%llu", kind, static_cast<int>(amount), s.remoteHitsMuted);
        return;
    }
    // Дружественный огонь выключен по умолчанию: игрок (Puppet) не ранит другого игрока. Урон себе (взрыв, ловушка) остаётся.
    if (thread() && s.installed && !s.friendlyFire && instigator && instigator != actor && isPuppet(actor) && isPuppet(instigator)) {
        if (++s.friendlySuppressed % 30 == 1) note("world_friendly_fire_blocked", "\"kind\":%d,\"amount\":%d,\"total\":%llu", kind, static_cast<int>(amount), s.friendlySuppressed);
        return;
    }
    if (thread() && s.client && s.ownActor && actor == s.ownActor && !s.hostDamage) {
        // Урон без источника (утопление, лава/слизь, падение, раздавило) — от мира вокруг СВОЕГО игрока, а тело этого игрока у хоста ставится в его
        // позу каждый тик и само не тонет (воздух у друга был бесконечным, а после обрыва связи накопленный урон убил его разом). Его считает
        // клиент: урон уходит хосту, тот наносит его телу игрока; здоровье, как всегда, приходит от хоста.
        if (!instigator && amount > 0 && s.active && s.selfCount < s.selfQueue.size()) {
            s.selfQueue[(s.selfHead + s.selfCount++) % s.selfQueue.size()] = {0, static_cast<std::uint16_t>(amount), static_cast<std::uint8_t>(kind & 0xff)};
            if (++s.selfLogged <= 30) note("world_self_damage", "\"amount\":%d,\"kind\":%d,\"hp\":%d", static_cast<int>(amount), kind, static_cast<int>(read<std::int16_t>(actor, 0x17a)));
        }
        if (++s.suppressedDamage % 60 == 1) note("world_own_damage_suppressed", "\"kind\":%d,\"amount\":%d,\"total\":%llu", kind, static_cast<int>(amount), s.suppressedDamage);
        return;
    }
    if (thread() && !s.client && s.active && !s.selfDamage && !instigator && s.remoteTest && s.remoteTest(actor)) { // its player reports it (ReqSelfDamage)
        if (++s.remoteSelfMuted % 60 == 1) note("world_remote_self_damage_muted", "\"kind\":%d,\"amount\":%d,\"total\":%llu", kind, static_cast<int>(amount), s.remoteSelfMuted);
        return;
    }
    if (thread() && s.remoteTest && s.remoteTest(actor)) { // тело другого игрока на хосте: боль не рисуется на HUD хоста
        const int before = s.hudKind; s.hudKind = 1;
        reinterpret_cast<DamageFn>(s.damage)(actor, instigator, kind, amount);
        s.hudKind = before;
        return;
    }
    if (thread() && s.installed && (s.active || !s.client) && !s.replaying && actor && !isPuppet(actor) && read<Byte*>(actor) != s.base + AiVtable) {
        // Разрушаемый предмет (не игрок и не враг): если этим ударом он погиб, номер актора карты уходит остальным (хост помнит его и без
        // клиентов: зашедший позже клиент разбивает его у себя тоже).
        const auto before = read<std::int16_t>(actor, 0x17a);
        reinterpret_cast<DamageFn>(s.damage)(actor, instigator, kind, amount);
        const int id = read<int>(actor, 0x180);
        const auto after = read<std::int16_t>(actor, 0x17a);
        if (!s.client && s.active && before > 0 && after > 0 && after < before && id >= 0 && id < 100000) queueHurt(id, after); // the hit flash for everyone
        if (before > 0 && read<std::int16_t>(actor, 0x17a) <= 0 && id >= 0 && id < 100000 && !s.brokenSeen.count(id) && s.breakCount < s.breakQueue.size()) {
            s.brokenSeen[id] = s.ticks;
            s.breakQueue[(s.breakHead + s.breakCount++) % s.breakQueue.size()] = id;
            if (++s.breakLogged <= 30) note("world_break_local", "\"id\":%d,\"vt_rva\":%llu,\"flags\":%u,\"kind\":%d,\"amount\":%d", id, static_cast<unsigned long long>(read<Byte*>(actor) - s.base), read<unsigned>(actor, 0x16c), kind, static_cast<int>(amount));
        }
        return;
    }
    if (thread() && s.installed && !s.client && s.active && actor && read<Byte*>(actor) == s.base + AiVtable) {
        // Хост: этим ударом враг погиб — сразу сообщить клиентам (EvEnemyDeath). «Разрывная» смерть (здоровье ниже -2 - здоровье/16 либо урон
        // типа 1/2: анимация дефиниции +0xc8) убирает врага из мира в тот же тик — снимок с его смертью клиент не получал вовсе, только
        // «актор исчез» через полсекунды: у клиента живой враг замирал и пропадал (friend's run 2026-11-12: «мобы диспавнятся»).
        const auto before = read<std::int16_t>(actor, 0x17a);
        reinterpret_cast<DamageFn>(s.damage)(actor, instigator, kind, amount);
        const auto after = read<std::int16_t>(actor, 0x17a);
        if (before > 0 && after > 0 && after < before) {   // wounded, alive: the others see the hit flash too (EvEnemyHurt)
            int id = read<int>(actor, 0x180);
            if (id < 0 || id >= 100000) { const auto dyn = hostDynamicId(static_cast<Byte*>(actor)); id = dyn != 0xffffffffu ? static_cast<int>(SphereMirrorTag | dyn) : -1; }
            if (id >= 0) queueHurt(id, after);
        }
        if (before > 0 && read<std::int16_t>(actor, 0x17a) <= 0) {
            int id = read<int>(actor, 0x180);
            if (id < 0 || id >= 100000) { const auto dyn = hostDynamicId(static_cast<Byte*>(actor)); id = dyn != 0xffffffffu ? static_cast<int>(SphereMirrorTag | dyn) : -1; }
            const auto* def = read<Byte*>(actor, 0x170);
            const auto* extremeAnim = def ? read<Byte*>(def, 0xc8) : nullptr;
            const bool extreme = extremeAnim && read<Byte*>(actor, 0x108) == extremeAnim;
            if (id >= 0 && s.deathCount < s.deathQueue.size()) s.deathQueue[(s.deathHead + s.deathCount++) % s.deathQueue.size()] = {id, extreme};
            if (++s.deathLogged <= 60) note("world_enemy_death", "\"id\":%d,\"extreme\":%s,\"hp\":%d,\"kind\":%d", id, extreme ? "true" : "false", static_cast<int>(read<std::int16_t>(actor, 0x17a)), kind);
        }
        return;
    }
    reinterpret_cast<DamageFn>(s.damage)(actor, instigator, kind, amount);
}
// Шары здоровья и патронов (kexSlavePickupHealth / kexSlavePickupAmmo): их подбор у хоста убирает шар у всех. Оружие, артефакты, куклы, ключи,
// анкхи не трогаем: оружие остаётся в мире для каждого, ключи и анкхи общие своими путями, артефакты каждый игрок берёт сам.
constexpr std::uint32_t HealthPickupVtable = 0x52c868, AmmoPickupVtable = 0x52cac8;
bool sphere(const void* a) { const auto* vt = read<const Byte*>(a); return vt == s.base + HealthPickupVtable || vt == s.base + AmmoPickupVtable; }
// Номер шара на проводе: номер актора карты (+0x180) или метка отражения порождённого шара хоста (SphereMirrorTag | номер хоста, см. applyDynamic).
int sphereWireId(const void* a) {
    const int id = read<int>(a, 0x180);
    if (id >= 0 && id < 100000) return id;
    if ((static_cast<std::uint32_t>(id) & 0xff000000u) == SphereMirrorTag) return id;
    return -1;
}
// OnTouch шара здоровья (0x1d8770) и патронов (0x1d8590). У хоста на них стоят хуки P14 (кому из игроков отдать); у клиента — эти.
// Раньше клиент брал шар у себя (здоровье, вспышка, шар исчез), а у хоста тело клиента касалось шара само — только если его поставили ровно на шар:
// часто не касалось, хост возвращал клиенту прежнее здоровье нативным уроном (лечение -> красная вспышка), шар оставался у хоста; иногда шар у
// хоста брал другой игрок. Теперь касание своего игрока у клиента только просит хост (ReqTouch); хост отдаёт шар телу этого игрока нативным
// OnTouch, убирает его у всех (EvPickup), а взявший клиент показывает подбор (звук, надпись, вспышки) по EvPickup на свой запрос.
constexpr std::uint32_t HealthTouchRva = 0x1d8770, AmmoTouchRva = 0x1d8590;
} // namespace (temporarily: healthCap is part of the public API)
// Потолок здоровья игрока, как в GiveHealth 0x1e0850: (анкхи + 1) * (100 на сложностях 1-2, иначе 200).
int healthCap(const unsigned char* player) {
    const int d = difficulty();
    const int ankhs = player ? std::clamp<int>(read<std::int16_t>(player, 0x84), 0, 8) : 0;
    return (ankhs + 1) * ((d == 1 || d == 2) ? 100 : 200);
}
namespace {
constexpr std::array<Byte, 16> HealthTouchPrefix{0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00};
constexpr std::array<Byte, 16> AmmoTouchPrefix{0x40, 0x56, 0x41, 0x56, 0x48, 0x83, 0xec, 0x28, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00, 0x00, 0x00};
// Касание своего игрока у клиента -> одна очередь ReqTouch (повтор того же актора того же вида не чаще раза в 30 тиков).
void pushTouch(TouchKind kind, int id, std::uint16_t extra = 0) {
    if (id < 0) return;
    const std::uint64_t key = (static_cast<std::uint64_t>(kind) << 32) | static_cast<std::uint32_t>(id);
    auto& last = s.touchAsked[key];
    if (last && s.ticks - last < 30) return;
    last = s.ticks ? s.ticks : 1;
    if (s.touchCount < s.touchQueue.size()) s.touchQueue[(s.touchHead + s.touchCount++) % s.touchQueue.size()] = Touch{id, kind, extra};
    if (++s.touchLogged <= 60) note("world_touch_asked", "\"kind\":%u,\"id\":%d,\"extra\":%u", static_cast<unsigned>(kind), id, static_cast<unsigned>(extra));
}
template <unsigned Kind> void __fastcall hookSphereTouch(void* pickup, void* toucher) {
    auto* original = reinterpret_cast<TouchFn>(Kind == 0 ? s.healthTouch : s.ammoTouch);
    if (!original) return; // only if one of the two hooks failed to install
    if (thread() && s.installed && s.client && s.active && toucher && toucher == s.ownActor && pickup && sphere(pickup)) {
        if (read<Byte>(pickup, 0x40) || read<std::int16_t>(toucher, 0x17a) <= 0) return;
        const int id = sphereWireId(pickup);
        if (id < 0) return; // шар, которого у хоста нет (свой случайный): не берётся вовсе — хост всё равно вернул бы прежнее здоровье
        auto& last = s.pickupAsked[id];
        if (last && s.ticks - last < 30) return;
        last = s.ticks ? s.ticks : 1;
        pushTouch(Kind == 0 ? TouchHealth : TouchAmmo, id);
        if (++s.askLogged <= 40) note("world_pickup_asked", "\"id\":%d,\"kind\":%u", id, Kind);
        return;
    }
    original(pickup, toucher);
}
void __fastcall hookConsume(void* pickup, void* toucher) {
    const int id = thread() && s.installed && pickup && sphere(pickup) ? read<int>(pickup, 0x180) : -1; // also with no client yet: a later joiner learns it
    // What the pickup is, read before consume removes it: a map actor (number), full health/ammo that comes back, a team item (kind + bit).
    int mapId = -1, cls = -1; std::int16_t type = -1; std::uint8_t bit = 0; const Byte* def = nullptr; bool local = false;
    if (thread() && s.installed && pickup) {
        const int n = read<int>(pickup, 0x180);
        mapId = n >= 0 && n < 100000 ? n : -1;
        def = read<const Byte*>(pickup, 0x170);
        cls = teamClassOf(pickup);
        if (def) { type = static_cast<std::int16_t>(read<int>(def)); bit = static_cast<std::uint8_t>(read<int>(def, 0x144) & 0xff); }
        local = toucher && toucher == localPuppet();
    }
    if (thread() && s.remoteTest && s.remoteTest(toucher)) {
        const int before = s.hudKind; s.hudKind = 2;
        reinterpret_cast<void(__fastcall*)(void*, void*)>(s.consume)(pickup, toucher);
        s.hudKind = before;
    } else reinterpret_cast<void(__fastcall*)(void*, void*)>(s.consume)(pickup, toucher);
    if (id >= 0 && id < 100000 && s.pickupCount < s.pickupQueue.size()) s.pickupQueue[(s.pickupHead + s.pickupCount++) % s.pickupQueue.size()] = id;
    const bool gone = pickup && read<Byte>(pickup, 0x40);
    if (mapId >= 0 && gone && respawnType(type)) {
        scheduleRespawn(mapId, type);
        if (++s.respawnLogged <= 60) note("world_respawn_scheduled", "\"id\":%d,\"type\":%d,\"due_ticks\":%llu", mapId, static_cast<int>(type), RespawnTicks);
    }
    if (cls >= 0 && TeamClasses[cls].kind != TeamNone && gone && bit < TeamClasses[cls].bits) {
        queueTeam({mapId, TeamClasses[cls].kind, bit, def, local});
        if (++s.teamLogged <= 60) note("world_team_item_taken", "\"id\":%d,\"kind\":%u,\"bit\":%u,\"by_host_player\":%s", mapId, static_cast<unsigned>(TeamClasses[cls].kind), static_cast<unsigned>(bit), local ? "true" : "false");
    }
}
// ---- Звуки игрока (EvSound / ReqSound). Номер звука на проводе — индекс в этой таблице: все звуки оружия из sprites/weapons/*_anim.txt
// (A_PlayLocalSound / A_PlayLoopingLocalSound) и звуки тела игрока из EXE (прыжок, боль, смерть, вода, удар током). Порядок не менять: он общий
// для всех машин одной версии мода.
constexpr std::array<const char*, 49> PlayerSounds{
    "sounds/machfire.wav", "sounds/machflesh.wav", "sounds/machhit.wav", "sounds/machup.wav", "sounds/machdown.wav",
    "sounds/pistolfire.wav", "sounds/m90fire.wav", "sounds/m90up.wav", "sounds/m90down.wav", "sounds/bombthrow.wav",
    "sounds/fthrowfire.wav", "sounds/fthrowup.wav", "sounds/fthrowdown.wav", "sounds/cstafffire.wav", "sounds/cstaffup.wav",
    "sounds/rafire.wav", "sounds/braceletfire.wav", "sounds/braceletup.wav", "sounds/braceletdown.wav", "sounds/blasted2.wav", "sounds/shockold.wav",
    "sounds/pjump01.wav", "sounds/pjump02.wav", "sounds/pjump03.wav", "sounds/pjump04.wav", "sounds/pjump05.wav", "sounds/fly.wav",
    "sounds/ppain01.wav", "sounds/ppain02.wav", "sounds/ppain03.wav", "sounds/pwpain01.wav", "sounds/pwpain02.wav", "sounds/pwpain03.wav",
    "sounds/pwpain04.wav", "sounds/pwpain05.wav", "sounds/pdeath01.wav", "sounds/pdeath02.wav", "sounds/pdeath03.wav", "sounds/pxdeath.wav",
    "sounds/pdrown.wav", "sounds/pshock.wav", "sounds/psizzle.wav", "sounds/pelectrocute.wav", "sounds/splash01.wav", "sounds/splash02.wav",
    "sounds/pwgasp.wav", "sounds/pwbreathe.wav", "sounds/dolphin01.wav", "sounds/dolphin02.wav"};
static_assert(PlayerSounds.size() <= 64, "sound index fits the per-sound rate table and the low byte of the wire value");
// PlaySound(actor, path, flag) 0x1d3b30 (A_PlayLocalSound, боль, прыжок ...), PlayLoopingSound(actor, path) 0x1d36b0 (A_PlayLoopingLocalSound,
// огнемёт), StopLoopingSounds(actor) 0x1d3930 (A_StopLoopingSounds).
constexpr std::uint32_t PlaySoundRva = 0x1d3b30, PlayLoopRva = 0x1d36b0, StopLoopRva = 0x1d3930, SoundFlag = 0x400;
constexpr std::array<Byte, 16> PlaySoundPrefix{0x40, 0x53, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x40, 0x48, 0x8b, 0xf1, 0x45, 0x0f, 0xb6, 0xf8};
constexpr std::array<Byte, 16> PlayLoopPrefix{0x48, 0x89, 0x5c, 0x24, 0x10, 0x55, 0x56, 0x57, 0x48, 0x83, 0xec, 0x40, 0x48, 0x8b, 0xf1, 0x33};
constexpr std::array<Byte, 16> StopLoopPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0xf9, 0x33, 0xdb, 0x48};
using PlaySoundFn = void(__fastcall*)(void*, const char*, bool);
using PlayLoopFn = void(__fastcall*)(void*, const char*);
int soundIndex(const char* path) {
    if (!path) return -1;
    __try { for (std::size_t i = 0; i < PlayerSounds.size(); ++i) if (_stricmp(path, PlayerSounds[i]) == 0) return static_cast<int>(i); }
    __except (EXCEPTION_EXECUTE_HANDLER) {}
    return -1;
}
Byte* ownSoundActor() { return !s.active ? nullptr : s.client ? s.ownActor : s.localActor ? s.localActor() : nullptr; }
void queueSound(const char* path, std::uint32_t flags) {
    const int idx = flags & SoundStop ? 0 : soundIndex(path);
    if (idx < 0) { if (++s.soundUnknownLogged <= 20) note("world_sound_unknown", "\"path\":\"%.60s\"", path ? path : ""); return; }
    if (!(flags & SoundStop)) {
        if (s.soundLastTick[idx] && s.ticks - s.soundLastTick[idx] < 2) return; // the same sound twice within a tick or two: once
        s.soundLastTick[idx] = s.ticks;
    }
    if (s.soundCount < s.soundQueue.size()) s.soundQueue[(s.soundHead + s.soundCount++) % s.soundQueue.size()] = static_cast<std::uint32_t>(idx) | flags;
}
// Звук на теле клиента у хоста: известный звук игрока не играется (его пришлёт сам клиент со своей машины, где прыжок, оружие и боль и случились).
bool mutedBody(void* actor, const char* path) { return !s.client && s.remoteTest && s.remoteTest(actor) && soundIndex(path) >= 0; }
void __fastcall hookPlaySound(void* actor, const char* path, bool flag) {
    if (thread() && s.installed && !s.soundReplay && actor) {
        if (actor == ownSoundActor()) queueSound(path, flag ? SoundFlag : 0);
        else if (mutedBody(actor, path)) return;
    }
    reinterpret_cast<PlaySoundFn>(s.playSound)(actor, path, flag);
}
void __fastcall hookPlayLoop(void* actor, const char* path) {
    if (thread() && s.installed && !s.soundReplay && actor) {
        if (actor == ownSoundActor()) queueSound(path, SoundLoop);
        else if (mutedBody(actor, path)) return;
    }
    reinterpret_cast<PlayLoopFn>(s.playLoop)(actor, path);
}
void __fastcall hookStopLoop(void* actor) {
    if (thread() && s.installed && !s.soundReplay && actor && actor == ownSoundActor()) queueSound(nullptr, SoundStop);
    reinterpret_cast<void(__fastcall*)(void*)>(s.stopLoop)(actor);
}
template<unsigned K> std::uintptr_t __fastcall hudSink(void* a, void* b, void* c, void* d) {
    if (s.hudKind && thread()) {
        // K: 3 сообщение, 4 рамка урона, 5 вспышка подбора, 6 вспышка полосы здоровья (шар здоровья, анкх), 7 рамка урона под водой, 8 вспышка
        // телепорта. Чужое тело на хосте берёт шар (2): ни надписи, ни вспышек; получает урон (1): ни рамок; любое чужое действие (3): ничего.
        const bool skip = s.hudKind == 3 || (s.hudKind == 2 && (K == 3 || K == 5 || K == 6)) || (s.hudKind == 1 && (K == 4 || K == 7));
        if (++s.hudLogged <= 40) note("world_hud_sink_remote_scope", "\"vslot\":%u,\"kind\":%d,\"skipped\":%s", K, s.hudKind, skip ? "true" : "false");
        if (skip) return 0;
    }
    return s.sinkOrig[K](a, b, c, d);
}
template<unsigned K> void hookHudSink(Byte* vtable) {
    auto* target = *reinterpret_cast<Byte**>(vtable + K * 8);
    const auto rva = static_cast<std::uint64_t>(target - s.base);
    if (rva < 0x1000 || rva >= 0x482000) { note("world_hud_sink_skipped", "\"vslot\":%u,\"reason\":\"outside_text\"", K); return; }
    // Queued: all six are switched on by ONE MH_ApplyQueued (each MinHook enable suspends every thread of the game: six in a row stalled the host's
    // tick ~0.2 s at the first join).
    if (MH_CreateHook(target, reinterpret_cast<void*>(&hudSink<K>), reinterpret_cast<void**>(&s.sinkOrig[K])) != MH_OK || MH_QueueEnableHook(target) != MH_OK) {
        note("world_hud_sink_skipped", "\"vslot\":%u,\"reason\":\"hook\",\"rva\":%llu", K, rva); return;
    }
    char hex[40]{}; for (int i = 0; i < 12; ++i) sprintf_s(hex + 2 * i, 3, "%02x", target[i]);
    note("world_hud_sink_ready", "\"vslot\":%u,\"rva\":%llu,\"bytes\":\"%s\"", K, rva, hex);
}
// Хост, один раз, на Sim-потоке, когда игра уже идёт (глобал HUD к этому времени точно построен).
void installHudSinks() {
    if (s.hudTried) return;
    auto* vtable = *reinterpret_cast<Byte**>(s.base + HudObjectRva);
    const auto vrva = static_cast<std::uint64_t>(vtable - s.base);
    if (!vtable || vrva < 0x482000 || vrva >= 0x59f000) { // the HUD is not built yet: try again on a later tick
        static unsigned waits = 0; if (++waits == 1 || waits % 600 == 0) note("world_hud_sink_skipped", "\"reason\":\"vtable\",\"rva\":%llu,\"waits\":%u", vrva, waits);
        return;
    }
    s.hudTried = true;
    hookHudSink<3>(vtable); hookHudSink<4>(vtable); hookHudSink<5>(vtable);
    // vtable +0x30/+0x38/+0x40 (kexSlaveHudLocal 0x52b1f0: 0x1c16d0/0x1c16e0/0x1c16f0 — только таймеры вспышек +0xa4/+0xa8/+0xac): полоса здоровья
    // мигала у хоста, когда шар здоровья брало тело друга (OnTouch 0x1d8770 зовёт +0x30 до consume), и рамка урона под водой (0x1dbd00, +0x38).
    hookHudSink<6>(vtable); hookHudSink<7>(vtable); hookHudSink<8>(vtable);
    if (MH_ApplyQueued() != MH_OK) note("world_hud_sink_skipped", "\"reason\":\"apply_queued\"");
}

int achOrdinal(const char* key) {
    if (!key) return -1;
    for (std::size_t i = 0; i < AchKey.size(); ++i) if (std::strcmp(key, AchKey[i]) == 0) return static_cast<int>(i);
    return -1;
}
// Игра зовёт SetAchievement на этой машине: свой Steam получает ключ как обычно, а ординал уходит второй стороне (один раз за ключ).
// PSE_ACH_DRYRUN=1 (смоук/разработка): нативный вызов не делается совсем, достижения пользователя не трогаются.
// SetAchievement (0x184110) silently refuses while the "modified game" byte 0xae90f4 is set; the pak mounter (0xb6790) sets it for any file
// from mods/ — our player sprite pak coop_sprites_john.kpf — so with the mod NO Steam achievement was ever granted (friend's run 2026-11-12:
// ACH_SANDALS called natively, nothing in Steam). The byte is read only by the achievement/stat calls (0x184110/0x184460/0x184640): it is
// cleared just around our native call and restored.
constexpr std::uint32_t ModdedFlagRva = 0xae90f4;
constexpr std::array<Byte, 7> ModdedCheck{0x80, 0x3d, 0x93, 0x4f, 0x96, 0x00, 0x00}; // cmp byte ptr [rip+0x964f93],0 at 0x18415a
std::uint8_t nativeAchievement(void* service, const char* key, int flag) {
    const bool exact = std::equal(ModdedCheck.begin(), ModdedCheck.end(), s.base + 0x18415a);
    Byte* modded = s.base + ModdedFlagRva;
    const Byte was = exact ? *modded : 0;
    if (exact) *modded = 0;
    const auto result = reinterpret_cast<AchFn>(s.ach)(service, key, flag);
    if (exact) *modded = was;
    note("ach_native", "\"key\":\"%s\",\"result\":%u,\"modded_flag\":%u,\"profile\":%s", key ? key : "", static_cast<unsigned>(result), static_cast<unsigned>(was), exact ? "true" : "false");
    return result;
}
std::uint8_t __fastcall hookAch(void* service, const char* key, int flag) {
    const int ord = thread() && s.installed ? achOrdinal(key) : -1;
    if (ord >= 0 && !s.replaying && s.active && !(s.achSeen >> ord & 1)) {
        s.achSeen |= 1u << ord; s.achLocal |= 1u << ord;
        note("ach_local", "\"key\":\"%s\",\"ordinal\":%d,\"dry_run\":%s", key, ord, s.achDryRun ? "true" : "false");
    }
    if (s.achDryRun && ord >= 0) { // tests: Steam is never touched; what the native call WOULD have met is logged
        note("ach_dryrun_native_state", "\"key\":\"%s\",\"modded_flag\":%u,\"profile\":%s", key, static_cast<unsigned>(*(s.base + ModdedFlagRva)),
            std::equal(ModdedCheck.begin(), ModdedCheck.end(), s.base + 0x18415a) ? "true" : "false");
        return 1;
    }
    return nativeAchievement(service, key, flag);
}

// Повтор чужого события (мовер, ключи, скрипт, разбитая ваза) — не действие этого игрока: его HUD-надписи и вспышки не показываются.
struct ForeignScope { int before; ForeignScope() : before(s.hudKind) { s.hudKind = 3; } ~ForeignScope() { s.hudKind = before; } };
// Сюжетные сцены, где скрипт двигает инициатора (instigator.GetOrigin().Lerp): TOMB и TOMBEND, скрипт 1 (Рамзес). Остальные скрипты игроков не двигают.
bool isScene(int num) {
    if (num != 1) return false;
    const auto o = map56::observe(s.base);
    if (!o.nameReadable || o.nameLength == 0) return false;
    const char* n = o.name.data();
    return _strnicmp(n, "maps/TOMB.MAP", 14) == 0 || _strnicmp(n, "maps/TOMBEND.MAP", 17) == 0;
}
void __fastcall hookScript(int num, void* instigator, float delay) {
    if (thread() && s.installed) {
        const auto ret = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - reinterpret_cast<std::uintptr_t>(s.base));
        const bool root = s.forceRoot || (ret >= ScriptRootLo && ret < ScriptRootHi);
        // Host: a story scene started by another player's BODY (it stands in the trigger) is played by the host's own player: scripts move/lock only
        // their instigator, so with the body as instigator the host's screen would not take part. The host player is gathered to the body, the
        // instigator becomes the host player (the client of that body plays the scene with its own player: its own trigger fires there).
        if (!s.client && !s.replaying && num == 1 && instigator && s.remoteTest && s.localActor && s.remoteTest(instigator) && !s.sceneSubstituted[num] && !s.sceneDone[num] && isScene(num)) {
            s.sceneSubstituted[num] = true; // once: the body stands in the trigger and the engine calls the script every tick
            if (Byte* p1 = s.localActor()) {
                const bool ok = gatherTo(p1, read<float>(instigator, 0x18), read<float>(instigator, 0x1c), read<float>(instigator, 0x20));
                note("script_instigator_host", "\"num\":%d,\"gathered\":%s", num, ok ? "true" : "false");
                if (ok) instigator = p1;
            }
        }
        const bool puppet = isPuppet(instigator);
        if (num > 0 && num < 256) {
            // Триггер-сектор, в котором игрок стоит, зовёт скрипт каждый тик (сам скрипт отсекает повтор флагом): по сети — один раз,
            // пока вызовы не прекратятся на 3 с.
            bool fresh = !s.scriptTick[num] || s.ticks - s.scriptTick[num] >= 180;
            if (root && puppet) s.scriptTick[num] = s.ticks;
            if (fresh && isScene(num) && !s.replaying) { if (s.sceneDone[num]) fresh = false; else if (root && puppet && s.active) s.sceneDone[num] = true; } // сцена идёт по сети один раз за мир
            if (root && puppet && fresh && !s.replaying && s.active && s.scriptCount < s.scriptQueue.size()) {
                ScriptCall c; c.num = num;
                c.x = read<float>(instigator, 0x18); c.y = read<float>(instigator, 0x1c); c.z = read<float>(instigator, 0x20); c.pos = std::isfinite(c.x + c.y + c.z) && std::fabs(c.x) < 32000 && std::fabs(c.y) < 32000 && std::fabs(c.z) < 32000;
                s.scriptQueue[(s.scriptHead + s.scriptCount++) % s.scriptQueue.size()] = c;
            }
            if (!root || !puppet || fresh) note("script_call", "\"num\":%d,\"ret_rva\":%u,\"root\":%s,\"puppet\":%s,\"replay\":%s,\"delay\":%.2f", num, ret, root ? "true" : "false", puppet ? "true" : "false", s.replaying ? "true" : "false", delay);
        }
    }
    reinterpret_cast<ScriptFn>(s.script)(num, instigator, delay);
}

void __fastcall hookKeyTouch(void* key, void* instigator) {
    Byte* owner = nullptr;
    if (thread() && s.installed && instigator && read<Byte*>(instigator) == s.base + PuppetVtable) owner = read<Byte*>(instigator, 0x1b8);
    const std::uint16_t before = owner ? read<std::uint16_t>(owner, 0x98) : 0;
    if (s.client && s.active && key && instigator == s.ownActor && thread()) pushTouch(TouchKey, read<int>(key, 0x180)); // the host's body takes it too
    s.keyTouch(key, instigator);
    if (!owner) return;
    const std::uint16_t gained = static_cast<std::uint16_t>(read<std::uint16_t>(owner, 0x98) & ~before & 0xf);
    if (gained && s.active && !s.replaying) { note("world_key_local", "\"gained\":%u,\"keys\":%u", gained, read<std::uint16_t>(owner, 0x98)); }
}

// Обход списков акторов по секторам (как в read-only переписи спавна host.cpp): sector+0x78 — голова двусвязного списка.
template <class F> void forEachActor(F&& f) {
    const auto count = sectorCount();
    auto* all = read<Byte*>(s.base, SectorsPtrRva);
    if (!all || count > 8192) return;
    for (std::uint64_t i = 0; i < count; ++i) {
        auto* head = read<Byte*>(all + i * SectorStride, 0x78);
        if (!head || read<Byte*>(head)) continue;
        auto* previous = head;
        auto* node = read<Byte*>(head, 8);
        unsigned walked = 0;
        while (node && read<Byte*>(node, 8)) {
            if (++walked > 4096 || read<Byte*>(node) != previous) break;
            auto* actor = read<Byte*>(node, 0x28);
            if (!actor || read<Byte*>(actor, 0x10) != node) break;
            const auto next = read<Byte*>(node, 8); // actor может удалить себя во время f
            if (f(actor, static_cast<int>(i))) return;
            previous = node;
            node = next;
        }
    }
}
Byte* findKeyActor(int keyType) {
    Byte* found = nullptr;
    forEachActor([&](Byte* actor, int) {
        if (read<Byte*>(actor) != s.base + KeyVtable) return false;
        const auto* def = read<Byte*>(actor, 0x170);
        if (!def || read<int>(def, 0x13c) != keyType || !(read<unsigned>(actor, 0x16c) & 0x100u)) return false;
        found = actor;
        return true;
    });
    return found;
}

void note(const char* event, const char* fmt, ...) {
    if (!s.log) return;
    char detail[600]{};
    va_list args; va_start(args, fmt);
    vsnprintf_s(detail, sizeof(detail), _TRUNCATE, fmt, args); va_end(args);
    s.log(event, "%s", detail);
}
}

// Скарабей (kexSlaveCheckpoint, vtable 0x5288f0): OnTouch 0x1a3b50 проверяет g_enableCheckpoints (GameInstance vtable +0x140), живой Puppet и зовёт
// MarkCheckpoint (vtable +0x118 = 0x1b5260): одна точка на всю игру в GameInstance +0x280 (номер скарабея карты) .. +0x298, а «Reload Last Checkpoint»
// (+0x120 = 0x1b5390) перезагружает весь уровень — для кооператива не годится. Каждый игрок отмечает свой скарабей: своё касание проходит родным путём
// (надпись, анимация), номер скарабея уходит в очередь; тело клиента у хоста скарабеев не касается — свой скарабей сообщает сам клиент.
constexpr std::uint32_t CheckpointTouchRva = 0x1a3b50, CheckpointVtable = 0x5288f0;
constexpr std::array<Byte, 16> CheckpointTouchPrefix{0x48, 0x89, 0x5c, 0x24, 0x20, 0x56, 0x48, 0x81, 0xec, 0xa0, 0x00, 0x00, 0x00, 0x48, 0x83, 0xb9};
void __fastcall hookCheckpointTouch(void* cp, void* toucher) {
    auto* original = reinterpret_cast<TouchFn>(s.checkpointTouch);
    if (!original) return;
    if (thread() && s.installed && s.active && cp && toucher) {
        if (!s.client && s.remoteTest && s.remoteTest(toucher)) return;
        const bool mine = s.client ? toucher == s.ownActor : (s.localActor && toucher == s.localActor());
        original(cp, toucher);
        if (mine) {
            const int id = read<int>(s.base + 0xaf33a0, 0x280), own = read<int>(cp, 0x180);
            if (id >= 0 && id == own && id != s.lastCheckpoint && (s.client || s.cpCount < s.cpQueue.size())) {
                s.lastCheckpoint = id;
                if (s.client) pushTouch(TouchScarab, id); else s.cpQueue[(s.cpHead + s.cpCount++) % s.cpQueue.size()] = id;
                note("world_checkpoint_local", "\"id\":%d,\"pos\":[%.0f,%.0f,%.0f]", id, read<float>(cp, 0x18), read<float>(cp, 0x1c), read<float>(cp, 0x20));
            }
        }
        return;
    }
    original(cp, toucher);
}
// Оружие (kexSlavePickupWeapon, vtable 0x52cb60): OnTouch 0x1d8470. У хоста на нём хук P16 (каждый игрок получает оружие, оно остаётся в мире);
// у клиента — этот: своё касание проходит родным путём (оружие сразу в руках) и уходит хосту (ReqTouch), тело этого игрока получает его там.
constexpr std::uint32_t WeaponTouchRva = 0x1d8470, WeaponVtable = 0x52cb60;
constexpr std::array<Byte, 16> WeaponTouchPrefix{0x48, 0x89, 0x5c, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0xb9, 0x70, 0x01, 0x00};
// Map pickup (kexSlavePickupMap, vtable 0x52c738): OnTouch 0x1d9140 (same prologue as the weapon one). Client: its own player's touch goes to
// the host too (it reveals its own map natively here). Host: whoever took it (its player, a client's body), every client reveals its map.
constexpr std::uint32_t MapTouchRva = 0x1d9140, MapVtable = 0x52c738, AutomapRva = 0xa43308;
extern const std::uint32_t LevelWindowRva;
extern const std::array<Byte, 16> LevelWindowPrefix;
void __fastcall hookLevelWindow(void* gi);
void __fastcall hookMapTouch(void* map, void* toucher) {
    auto* original = reinterpret_cast<TouchFn>(s.mapTouch);
    if (!original) return;
    const bool before = map && read<Byte>(map, 0x40);
    if (thread() && s.installed && s.client && s.active && map && toucher && toucher == s.ownActor) pushTouch(TouchMap, read<int>(map, 0x180));
    original(map, toucher);
    if (thread() && s.installed && !s.client && s.active && map && !before && read<Byte>(map, 0x40)) {
        s.mapRevealPending = true; note("world_map_taken", "\"by_remote\":%s", s.remoteTest && s.remoteTest(toucher) ? "true" : "false");
    }
}
void __fastcall hookWeaponTouch(void* weapon, void* toucher) {
    auto* original = reinterpret_cast<TouchFn>(s.weaponTouch);
    if (!original) return;
    if (thread() && s.installed && s.client && s.active && weapon && toucher && toucher == s.ownActor) pushTouch(TouchWeapon, read<int>(weapon, 0x180));
    original(weapon, toucher);
}
// OnTouch of the classes in TeamClasses (K = index). The stock OnTouch of an artifact, a doll or a transmitter opens the inventory screen of THIS
// machine (0xa43f30 vtable +0x20/+0x28: +0x1b0 = 1, the local player's input cleared) whoever touched it.
// Host: the body of another player never takes one of them here (its player takes them in its own game: an artifact is its own, a doll or a
//   transmitter it reports); the ankh entry is P14's (gameplay_p14.cpp), not hooked here.
// Client, its own player: an ankh is only asked for (the host's P14 gives it to the whole team, health with it, and EvTeamItem brings it back
//   here: no local health ahead of the host); a doll or a transmitter is the stock pickup here (screen, message), then reported to the host so
//   that every other player gets it. Artifacts are not hooked on a client (each player's own pickup).
template <unsigned K> void __fastcall hookTeamTouch(void* item, void* toucher) {
    auto* original = reinterpret_cast<TouchFn>(s.teamTouch[K]);
    if (!original) return;
    if (thread() && s.installed && item && toucher) {
        if (!s.client) {
            if (s.remoteTest && s.remoteTest(toucher)) {
                static unsigned logged = 0; if (++logged <= 20) note("world_team_touch_body_skipped", "\"class\":%u,\"id\":%d", K, read<int>(item, 0x180));
                return;
            }
        } else if (s.active && toucher == s.ownActor && TeamClasses[K].kind != TeamNone) {
            const int id = read<int>(item, 0x180);
            const auto* def = read<const Byte*>(item, 0x170);
            const int bit = def ? read<int>(def, 0x144) : -1;
            if (id >= 0 && id < 100000 && bit >= 0 && bit < TeamClasses[K].bits && !read<Byte>(item, 0x40) && read<std::int16_t>(toucher, 0x17a) > 0) {
                const auto extra = static_cast<std::uint16_t>(TeamClasses[K].kind | (bit << 8));
                if constexpr (TeamClasses[K].kind == TeamAnkh) { pushTouch(TouchTeam, id, extra); return; }
                else {
                    original(item, toucher);
                    if (read<Byte>(item, 0x40)) pushTouch(TouchTeam, id, extra);
                    return;
                }
            }
        }
    }
    original(item, toucher);
}
// Ловушки карты (kexFireballSpawner: огненные шары, лазеры, валуны). Игрок в секторе-триггере с меткой T включает ловушки с меткой T и выключает
// ловушки с меткой T-1 (0x1bed90, каждый тик, пока он там стоит); включение взводит таймер ловушки, и она стреляет сразу (OnActivate 0x1e7400).
// В одиночной игре игрок один и стоит в одном секторе. У хоста игроков несколько: один стоит в секторе, включающем ловушку, другой — в секторе,
// её выключающем, и ловушка каждый тик выключается и включается заново — стреляет КАЖДЫЙ тик: сплошная «змея» шаров и звука (friend's run
// 2026-11-12). Собственный период ловушки (тик 0x1e7200) — 120 тиков у шаров и валунов, 20 у лазера; выстрел той же ловушки (SpawnFireball
// 0x1e7860) раньше чем через 100 / 16 тиков после предыдущего пропускается (чуть меньше периода, чтобы не съесть законный выстрел).
constexpr std::uint32_t SpawnerFireRva = 0x1e7860, SpawnerVtable = 0x52da40;
constexpr std::array<Byte, 16> SpawnerFirePrefix{0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xec, 0x70, 0x0f, 0x29, 0x74, 0x24, 0x60, 0x48, 0x8b, 0xf1};
constexpr int LaserSpawnerType = 126; // defs/defines.txt: Special_FireballSpawner 25, Special_LaserSpawner 126, Special_BoulderSpawner 128
void __fastcall hookSpawnerFire(void* spawner, int face, int poly) {
    if (thread() && s.installed && !s.client && s.active && spawner) {
        const int index = read<int>(spawner, 0x180);
        auto* actors = read<Byte*>(s.base, MapActorsRva);
        if (index >= 0 && actors && static_cast<std::uint64_t>(index) < read<std::uint64_t>(s.base, MapActorCountRva)) {
            const std::uint64_t period = read<std::int16_t>(actors + static_cast<std::size_t>(index) * MapActorStride) == LaserSpawnerType ? 16 : 100;
            auto& last = s.spawnerFired[index];
            if (last && s.ticks - last < period && !s.trapNoLimit) {
                if (++s.spawnerSkipped % 120 == 1) note("world_trap_refire_skipped", "\"actor\":%d,\"since\":%llu,\"total\":%llu", index, s.ticks - last, s.spawnerSkipped);
                if (index == s.trapDebugId) ++s.trapDebugSkips;
                return;
            }
            last = s.ticks;
            if (index == s.trapDebugId) ++s.trapDebugShots;
        }
    }
    reinterpret_cast<void(__fastcall*)(void*, int, int)>(s.spawnerFire)(spawner, face, poly);
}
// Тест (хост): PSE_DEBUG_TRAP_THRASH="номер ловушки карты" + PSE_DEBUG_TRAP_FILE — пока файл есть (240 тиков), каждый тик выключать и включать эту
// ловушку родными OnDeactivate / OnActivate (vtable +0x60 / +0x58): то, что делает движок, когда один игрок стоит в секторе её включения, а
// другой — в секторе выключения. PSE_DEBUG_TRAP_NOLIMIT=1 — без ограничителя выстрелов (поведение движка как есть: выстрел каждый тик).
void debugTrapThrash() {
    static int id = -2; static unsigned left = 240;
    if (id == -2) { char v[16]{}; id = GetEnvironmentVariableA("PSE_DEBUG_TRAP_THRASH", v, sizeof(v)) ? std::atoi(v) : -1; }
    if (id < 0 || !left || !thread() || !s.installed || s.client || !s.active) return;
    char file[MAX_PATH]{};
    if (!GetEnvironmentVariableA("PSE_DEBUG_TRAP_FILE", file, sizeof(file)) || GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    Byte* trap = nullptr;
    forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + SpawnerVtable || read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; trap = a; return true; });
    if (!trap) { left = 0; note("world_debug_trap", "\"id\":%d,\"found\":false", id); return; }
    s.trapDebugId = id;
    auto* vt = read<Byte**>(trap);
    reinterpret_cast<void(__fastcall*)(void*, void*)>(vt[12])(trap, nullptr); // OnDeactivate (0x1e74f0)
    reinterpret_cast<void(__fastcall*)(void*, void*)>(vt[11])(trap, nullptr); // OnActivate (0x1e7400): the timer is primed, the trap fires on its next tick
    if (--left % 60 == 0) note("world_debug_trap", "\"id\":%d,\"found\":true,\"left\":%u,\"shots\":%u,\"skipped\":%u,\"limit\":%s", id, left, s.trapDebugShots, s.trapDebugSkips, s.trapNoLimit ? "false" : "true");
}
bool install(Byte* base, std::uint32_t simTid, Logger log, bool host) {
    s.base = base; s.tid = simTid; s.log = log;
    if (GetCurrentThreadId() != simTid) return false;
    if (!std::equal(SpawnPrefix.begin(), SpawnPrefix.end(), base + SpawnRva) ||
        !std::equal(KeyPrefix.begin(), KeyPrefix.end(), base + KeyTouchRva)) { note("world_profile_mismatch", "\"site\":\"spawn_or_key\""); return false; }
    if (MH_CreateHook(base + SpawnRva, reinterpret_cast<void*>(&hookSpawn), reinterpret_cast<void**>(&s.spawn)) != MH_OK ||
        MH_EnableHook(base + SpawnRva) != MH_OK) { note("world_hook_failed", "\"site\":\"SpawnMover\""); return false; }
    if (MH_CreateHook(base + KeyTouchRva, reinterpret_cast<void*>(&hookKeyTouch), reinterpret_cast<void**>(&s.keyTouch)) != MH_OK ||
        MH_EnableHook(base + KeyTouchRva) != MH_OK) { note("world_hook_failed", "\"site\":\"KeyOnTouch\""); return false; }
    s.client = !host;
    {   // Достижения: хук нужен всегда; без точного совпадения профиля мод остаётся рабочим, но достижения не общие.
        char v[8]{};
        s.achDryRun = GetEnvironmentVariableA("PSE_ACH_DRYRUN", v, sizeof(v)) && v[0] == '1';
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_ACH" : "PSE_DEBUG_ACH_CLIENT", v, sizeof(v))) s.debugAch = std::atoi(v);
        if (!std::equal(AchPrefix.begin(), AchPrefix.end(), base + AchRva)) note("world_profile_mismatch", "\"site\":\"achievement\"");
        else if (MH_CreateHook(base + AchRva, reinterpret_cast<void*>(&hookAch), &s.ach) != MH_OK || MH_EnableHook(base + AchRva) != MH_OK) note("world_hook_failed", "\"site\":\"Achievement\"");
        else note("ach_hook_ready", "\"rva\":%u,\"dry_run\":%s", AchRva, s.achDryRun ? "true" : "false");
    }
    {   // Сюжетные сцены уровня (скрипты карты): без точного профиля мод работает, но сцены не общие.
        if (!std::equal(ScriptPrefix.begin(), ScriptPrefix.end(), base + ScriptRva)) note("world_profile_mismatch", "\"site\":\"script\"");
        else if (MH_CreateHook(base + ScriptRva, reinterpret_cast<void*>(&hookScript), &s.script) != MH_OK || MH_EnableHook(base + ScriptRva) != MH_OK) note("world_hook_failed", "\"site\":\"MapScript\"");
        else note("script_hook_ready", "\"rva\":%u", ScriptRva);
        char v[8]{};
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_SCRIPT" : "PSE_DEBUG_SCRIPT_CLIENT", v, sizeof(v))) s.debugScriptNum = std::atoi(v);
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_BREAK" : "PSE_DEBUG_BREAK_CLIENT", v, sizeof(v))) s.debugBreak = std::atoi(v); // test: break the map actor with this number at world tick 350
    }
    {   // Урон: клиент глушит локальный урон своему игроку, обе стороны — дружественный огонь (по умолчанию выключен, PSE_FRIENDLY_FIRE=1 включает).
        char v[8]{};
        s.friendlyFire = GetEnvironmentVariableA("PSE_FRIENDLY_FIRE", v, sizeof(v)) && v[0] == '1';
        if (!std::equal(DamagePrefix.begin(), DamagePrefix.end(), base + DamageRva)) { note("world_profile_mismatch", "\"site\":\"damage\""); return false; }
        if (MH_CreateHook(base + DamageRva, reinterpret_cast<void*>(&hookDamage), &s.damage) != MH_OK || MH_EnableHook(base + DamageRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"Damage\""); return false;
        }
    }
    {   // Звуки игрока: без точного профиля мод работает, но звуков других игроков не слышно.
        if (!std::equal(PlaySoundPrefix.begin(), PlaySoundPrefix.end(), base + PlaySoundRva) || !std::equal(PlayLoopPrefix.begin(), PlayLoopPrefix.end(), base + PlayLoopRva) ||
            !std::equal(StopLoopPrefix.begin(), StopLoopPrefix.end(), base + StopLoopRva)) note("world_profile_mismatch", "\"site\":\"sound\"");
        else if (MH_CreateHook(base + PlaySoundRva, reinterpret_cast<void*>(&hookPlaySound), &s.playSound) != MH_OK || MH_EnableHook(base + PlaySoundRva) != MH_OK ||
                 MH_CreateHook(base + PlayLoopRva, reinterpret_cast<void*>(&hookPlayLoop), &s.playLoop) != MH_OK || MH_EnableHook(base + PlayLoopRva) != MH_OK ||
                 MH_CreateHook(base + StopLoopRva, reinterpret_cast<void*>(&hookStopLoop), &s.stopLoop) != MH_OK || MH_EnableHook(base + StopLoopRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"Sound\""); s.playSound = s.playLoop = s.stopLoop = nullptr;
        } else note("sound_hook_ready", "\"sounds\":%zu", PlayerSounds.size());
    }
    {   // Рычаги и таймерные лазеры: обе стороны перехватывают UseWallSwitch, ResetWallSwitchFromTag и SendRemoteTrigger
        // (хост и клиент докрашивают соседние полигоны многополигонального рычага без повторного SendRemoteTrigger);
        // клиент также придерживает таймер лазера до команды хоста и блокирует не-рычажные локальные триггеры лазеров.
        const bool ok = std::equal(UseSwitchPrefix.begin(), UseSwitchPrefix.end(), base + UseSwitchRva) &&
                        std::equal(ResetSwitchPrefix.begin(), ResetSwitchPrefix.end(), base + ResetSwitchRva) &&
                        std::equal(RemoteTriggerPrefix.begin(), RemoteTriggerPrefix.end(), base + RemoteTriggerRva);
        if (!ok) note("world_profile_mismatch", "\"site\":\"switch\"");
        else if (MH_CreateHook(base + UseSwitchRva, reinterpret_cast<void*>(&hookUseSwitch), &s.useSwitch) != MH_OK || MH_EnableHook(base + UseSwitchRva) != MH_OK ||
                 MH_CreateHook(base + ResetSwitchRva, reinterpret_cast<void*>(&hookResetSwitch), &s.resetSwitch) != MH_OK || MH_EnableHook(base + ResetSwitchRva) != MH_OK ||
                 MH_CreateHook(base + RemoteTriggerRva, reinterpret_cast<void*>(&hookRemoteTrigger), &s.remoteTrigger) != MH_OK || MH_EnableHook(base + RemoteTriggerRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"Switch\""); s.useSwitch = s.resetSwitch = s.remoteTrigger = nullptr;
        } else note("switch_hook_ready", "\"role\":\"%s\"", host ? "host" : "client");
        if (!host) {
            if (!std::equal(LaserTickPrefix.begin(), LaserTickPrefix.end(), base + LaserTickRva) ||
                !std::equal(LaserTriggerPrefix.begin(), LaserTriggerPrefix.end(), base + LaserTriggerRva) ||
                !std::equal(LaserDeactivatePrefix.begin(), LaserDeactivatePrefix.end(), base + LaserDeactivateRva) ||
                !std::equal(LaserDisablePrefix.begin(), LaserDisablePrefix.end(), base + LaserDisableRva) ||
                !std::equal(LaserEnablePrefix.begin(), LaserEnablePrefix.end(), base + LaserEnableRva))
                note("world_profile_mismatch", "\"site\":\"laser\"");
            else if (MH_CreateHook(base + LaserTickRva, reinterpret_cast<void*>(&hookLaserTick), &s.laserTick) != MH_OK || MH_EnableHook(base + LaserTickRva) != MH_OK ||
                     MH_CreateHook(base + LaserTriggerRva, reinterpret_cast<void*>(&hookLaserTrigger), &s.laserTrigger) != MH_OK || MH_EnableHook(base + LaserTriggerRva) != MH_OK ||
                     MH_CreateHook(base + LaserDeactivateRva, reinterpret_cast<void*>(&hookLaserDeactivate), &s.laserDeactivate) != MH_OK || MH_EnableHook(base + LaserDeactivateRva) != MH_OK) {
                note("world_hook_failed", "\"site\":\"Laser\""); s.laserTick = s.laserTrigger = s.laserDeactivate = nullptr;
            } else note("laser_hook_ready", "\"rva\":%u,\"trigger_rva\":%u,\"deactivate_rva\":%u", LaserTickRva, LaserTriggerRva, LaserDeactivateRva);
        }
    }
    if (!std::equal(CheckpointTouchPrefix.begin(), CheckpointTouchPrefix.end(), base + CheckpointTouchRva)) note("world_profile_mismatch", "\"site\":\"checkpoint\"");
    else if (MH_CreateHook(base + CheckpointTouchRva, reinterpret_cast<void*>(&hookCheckpointTouch), &s.checkpointTouch) != MH_OK || MH_EnableHook(base + CheckpointTouchRva) != MH_OK) {
        note("world_hook_failed", "\"site\":\"Checkpoint\""); s.checkpointTouch = nullptr;
    } else note("checkpoint_hook_ready", "\"rva\":%u", CheckpointTouchRva);
    if (host) {
        if (!std::equal(ConsumePrefix.begin(), ConsumePrefix.end(), base + ConsumeRva)) note("world_profile_mismatch", "\"site\":\"consume\"");
        else if (MH_CreateHook(base + ConsumeRva, reinterpret_cast<void*>(&hookConsume), &s.consume) != MH_OK || MH_EnableHook(base + ConsumeRva) != MH_OK) note("world_hook_failed", "\"site\":\"Consume\"");
        // Ловушки карты стреляют не чаще собственного периода (несколько игроков в секторах включения и выключения — см. hookSpawnerFire).
        if (!std::equal(SpawnerFirePrefix.begin(), SpawnerFirePrefix.end(), base + SpawnerFireRva)) note("world_profile_mismatch", "\"site\":\"trap_fire\"");
        else if (MH_CreateHook(base + SpawnerFireRva, reinterpret_cast<void*>(&hookSpawnerFire), &s.spawnerFire) != MH_OK || MH_EnableHook(base + SpawnerFireRva) != MH_OK) note("world_hook_failed", "\"site\":\"TrapFire\"");
        else note("trap_hook_ready", "\"rva\":%u", SpawnerFireRva);
        { char v[4]{}; s.trapNoLimit = GetEnvironmentVariableA("PSE_DEBUG_TRAP_NOLIMIT", v, sizeof(v)) > 0 && v[0] == '1'; } // test only
    } else { // клиент: шары своего игрока берёт хост (у хоста на этих адресах хуки P14)
        if (!std::equal(HealthTouchPrefix.begin(), HealthTouchPrefix.end(), base + HealthTouchRva) || !std::equal(AmmoTouchPrefix.begin(), AmmoTouchPrefix.end(), base + AmmoTouchRva) ||
            !std::equal(ConsumePrefix.begin(), ConsumePrefix.end(), base + ConsumeRva)) note("world_profile_mismatch", "\"site\":\"sphere_touch\"");
        else if (MH_CreateHook(base + HealthTouchRva, reinterpret_cast<void*>(&hookSphereTouch<0>), &s.healthTouch) != MH_OK || MH_EnableHook(base + HealthTouchRva) != MH_OK ||
                 MH_CreateHook(base + AmmoTouchRva, reinterpret_cast<void*>(&hookSphereTouch<1>), &s.ammoTouch) != MH_OK || MH_EnableHook(base + AmmoTouchRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"SphereTouch\""); s.healthTouch = s.ammoTouch = nullptr;
        } else note("sphere_hook_ready", "\"health_rva\":%u,\"ammo_rva\":%u", HealthTouchRva, AmmoTouchRva);
        if (!std::equal(WeaponTouchPrefix.begin(), WeaponTouchPrefix.end(), base + WeaponTouchRva)) note("world_profile_mismatch", "\"site\":\"weapon_touch\"");
        else if (MH_CreateHook(base + WeaponTouchRva, reinterpret_cast<void*>(&hookWeaponTouch), &s.weaponTouch) != MH_OK || MH_EnableHook(base + WeaponTouchRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"WeaponTouch\""); s.weaponTouch = nullptr;
        } else note("touch_hook_ready", "\"weapon_rva\":%u", WeaponTouchRva);
    }
    if (!std::equal(LevelWindowPrefix.begin(), LevelWindowPrefix.end(), base + LevelWindowRva)) note("world_profile_mismatch", "\"site\":\"level_window\"");
    else if (MH_CreateHook(base + LevelWindowRva, reinterpret_cast<void*>(&hookLevelWindow), &s.levelWindow) != MH_OK || MH_EnableHook(base + LevelWindowRva) != MH_OK) {
        note("world_hook_failed", "\"site\":\"LevelWindow\""); s.levelWindow = nullptr;
    } else note("level_window_hook_ready", "\"rva\":%u", LevelWindowRva);
    if (!std::equal(WeaponTouchPrefix.begin(), WeaponTouchPrefix.end(), base + MapTouchRva)) note("world_profile_mismatch", "\"site\":\"map_touch\"");
    else if (MH_CreateHook(base + MapTouchRva, reinterpret_cast<void*>(&hookMapTouch), &s.mapTouch) != MH_OK || MH_EnableHook(base + MapTouchRva) != MH_OK) {
        note("world_hook_failed", "\"site\":\"MapTouch\""); s.mapTouch = nullptr;
    } else note("map_touch_hook_ready", "\"rva\":%u", MapTouchRva);
    {   // Team items and artifacts (hookTeamTouch): host - doll, transmitter, artifact (the ankh entry is P14's); client - ankh, doll, transmitter.
        using HookFn = void(__fastcall*)(void*, void*);
        const HookFn hooks[4]{&hookTeamTouch<0>, &hookTeamTouch<1>, &hookTeamTouch<2>, &hookTeamTouch<3>};
        for (unsigned k = 0; k < TeamClasses.size(); ++k) {
            if (host ? k == AnkhClass : k == ArtifactClass) continue;
            const auto& c = TeamClasses[k];
            if (!std::equal(c.prefix.begin(), c.prefix.end(), base + c.touchRva)) { note("world_profile_mismatch", "\"site\":\"team_touch\",\"class\":%u", k); continue; }
            if (MH_CreateHook(base + c.touchRva, reinterpret_cast<void*>(hooks[k]), &s.teamTouch[k]) != MH_OK || MH_EnableHook(base + c.touchRva) != MH_OK) {
                note("world_hook_failed", "\"site\":\"TeamTouch\",\"class\":%u", k); s.teamTouch[k] = nullptr; continue;
            }
            note("team_touch_hook_ready", "\"class\":%u,\"rva\":%u", k, c.touchRva);
        }
    }
    if (!host) { // враги хоста: ИИ клиента заменён репликой, пока приходят снимки
        if (!std::equal(AiTickPrefix.begin(), AiTickPrefix.end(), base + AiTickRva) || !std::equal(AiDamagePrefix.begin(), AiDamagePrefix.end(), base + AiDamageRva) ||
            !std::equal(ChangeAnimPrefix.begin(), ChangeAnimPrefix.end(), base + ChangeAnimRva)) {
            note("world_profile_mismatch", "\"site\":\"ai\""); return false;
        }
        if (MH_CreateHook(base + AiTickRva, reinterpret_cast<void*>(&hookAiTick), &s.aiTick) != MH_OK || MH_EnableHook(base + AiTickRva) != MH_OK ||
            MH_CreateHook(base + AiDamageRva, reinterpret_cast<void*>(&hookAiDamage), &s.aiDamage) != MH_OK || MH_EnableHook(base + AiDamageRva) != MH_OK) {
            note("world_hook_failed", "\"site\":\"AI\""); return false;
        }
    }
    s.installed = true;
    {   // Тестовый запуск без игрока у двери: PSE_DEBUG_MOVER="класс,type,сектор" (класс 0=Door). Игрой не используется.
        char v[64]{};
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_MOVER" : "PSE_DEBUG_MOVER_CLIENT", v, sizeof(v))) {
            if (std::strcmp(v, "auto") == 0) { s.debugCls = 0; s.debugType = 1; s.debugSector = -2; }
            else if (std::strcmp(v, "auto2") == 0) { s.debugCls = 0; s.debugType = 1; s.debugSector = -3; }
            else if (sscanf_s(v, "%d,%d,%d", &s.debugCls, &s.debugType, &s.debugSector) != 3) s.debugCls = -1;
        }
    }
    {
        char v[16]{};
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_KEY" : "PSE_DEBUG_KEY_CLIENT", v, sizeof(v))) s.debugKeyBits = static_cast<std::uint16_t>(std::atoi(v) & 0xf);
    }
    {
        char v[96]{};
        if (GetEnvironmentVariableA(host ? "PSE_DEBUG_TELEPORT" : "PSE_DEBUG_TELEPORT_CLIENT", v, sizeof(v)))
            s.debugTeleportOn = sscanf_s(v, "%f,%f,%f,%f", &s.debugTx, &s.debugTy, &s.debugTyaw, &s.debugTz) >= 3; // x,y,yaw[,z]: z — высота, на которой искать сектор (по умолчанию высота актора)
    }
    {
        char v[16]{};
        if (GetEnvironmentVariableA("PSE_DEBUG_ENEMY", v, sizeof(v))) s.debugEnemy = std::atoi(v);
        if (host && GetEnvironmentVariableA("PSE_DEBUG_KILL", v, sizeof(v))) s.debugKill = std::atoi(v);
    }
    note("world_hooks_ready", "\"spawn_rva\":%u,\"key_touch_rva\":%u", SpawnRva, KeyTouchRva);
    return true;
}

std::uint32_t popSound() {
    if (!s.soundCount) return 0xffffffffu;
    const auto v = s.soundQueue[s.soundHead]; s.soundHead = (s.soundHead + 1) % s.soundQueue.size(); --s.soundCount;
    if (++s.soundsSent <= 20) note("world_sound_sent", "\"sound\":%u,\"path\":\"%s\"", v, v & SoundStop ? "stop" : PlayerSounds[v & 0xff]);
    return v;
}
// The death cries of a player (Puppet death 0x1dbd00: pdrown / pdeath01 / pdeath03; lava 0x1decc0: psizzle + pdeath02; gibs: pxdeath).
bool deathSound(std::uint32_t sound) {
    if (sound & (SoundLoop | SoundStop) || (sound & 0xff) >= PlayerSounds.size()) return false;
    const char* p = PlayerSounds[sound & 0xff];
    return std::strncmp(p, "sounds/pdeath", 13) == 0 || std::strcmp(p, "sounds/pxdeath.wav") == 0 || std::strcmp(p, "sounds/pdrown.wav") == 0 ||
           std::strcmp(p, "sounds/psizzle.wav") == 0;
}
void playPlayerSound(Byte* actor, std::uint32_t sound) {
    if (!thread() || !s.installed || !s.playSound || (sound & 0xff) >= PlayerSounds.size()) return;
    // Another player's death is heard by everyone, wherever they are. PlaySound (0x1d3b30) plays nothing on an object farther than
    // g_object_sound_distance_max (cvar 0xaf44d0, 2500) from the listener and places the rest in the world; on the listener's own Puppet it plays
    // at the listener, like one's own death. So the death cry goes to this player's own Puppet (also when that player's proxy is not there).
    if (deathSound(sound)) if (Byte* own = ownSoundActor()) {
        static unsigned logged = 0; if (++logged <= 20) note("world_death_sound_global", "\"sound\":%u,\"path\":\"%s\",\"proxy\":%s", sound, PlayerSounds[sound & 0xff], actor ? "true" : "false");
        actor = own;
    }
    if (!actor) return;
    ForeignScope foreign; s.soundReplay = true;
    // Через собственные хуки (адрес функции): флаг soundReplay не даёт повтору уйти обратно в сеть.
    if (sound & SoundStop) reinterpret_cast<void(__fastcall*)(void*)>(s.base + StopLoopRva)(actor);
    else if (sound & SoundLoop) reinterpret_cast<PlayLoopFn>(s.base + PlayLoopRva)(actor, PlayerSounds[sound & 0xff]);
    else reinterpret_cast<PlaySoundFn>(s.base + PlaySoundRva)(actor, PlayerSounds[sound & 0xff], (sound & SoundFlag) != 0);
    s.soundReplay = false;
    static unsigned logged = 0; if (++logged <= 20) note("world_sound_played", "\"sound\":%u", sound);
}
void setRemoteBodyTest(bool (*test)(const void*)) { s.remoteTest = test; }
void setLocalActorGetter(unsigned char* (*get)()) { s.localActor = get; }
int setHudKind(int kind) { const int before = s.hudKind; s.hudKind = kind; return before; }
void setNoPause(bool on);
void setActive(bool on) {
    if (!thread()) return;
    if (on && on == s.active && s.installed) trackMovers(); // (not on the first active tick: the queues are reset just below)
    if (on) {
        ++s.ticks;
        if (s.installed) installHudSinks();
        if (s.debugBreak >= 0 && s.ticks == 350) {
            const int want = s.debugBreak; s.debugBreak = -1;
            Byte* target = nullptr;
            forEachActor([&](Byte* a, int) { if (isPuppet(a) || read<Byte*>(a) == s.base + AiVtable || read<int>(a, 0x180) != want || read<std::int16_t>(a, 0x17a) <= 0) return false; target = a; return true; });
            note("world_debug_break", "\"id\":%d,\"found\":%s", want, target ? "true" : "false");
            if (target) hookDamage(target, nullptr, 0, 30000);
        }
        if (s.debugEnemy >= 0 && s.ticks % 30 == 0)
            forEachActor([&](Byte* a, int sector) {
                if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != s.debugEnemy) return false;
                note("world_enemy_probe", "\"id\":%d,\"pos\":[%.1f,%.1f,%.1f],\"yaw\":%.2f,\"hp\":%d,\"ai\":%d,\"anim\":\"%p\",\"frame\":%d,\"sector\":%d,\"replica\":%s,\"f16c\":\"%x\",\"f1c0\":\"%x\",\"scale\":%.2f,\"anim_off\":%d", s.debugEnemy,
                     read<float>(a, 0x18), read<float>(a, 0x1c), read<float>(a, 0x20), read<float>(a, 0x38), read<std::int16_t>(a, 0x17a), read<int>(a, 0x1b8), read<void*>(a, 0x108), read<int>(a, 0x178), sector, replicaOn() ? "true" : "false", read<unsigned>(a, 0x16c), read<unsigned>(a, 0x1c0), read<float>(a, 0x124), animOffset(a));
                return true;
            });
        if (s.ticks % 20 == 0)
            for (auto& w : s.watch) if (w.left) {
                --w.left; const auto p = probe(w.sector);
                note("world_sector_watch", "\"sector\":%d,\"flags\":%u,\"floor_d\":%.3f,\"ceiling_d\":%.3f,\"left\":%u", w.sector, p.flags, p.floorD, p.ceilingD, w.left);
            }
    }
    if (!on) s.ownActor = nullptr;
    if (on == s.active) return;
    s.active = on;
    setNoPause(on);
    s.head = s.count = 0; s.sceneDone.fill(false); s.sceneSubstituted.fill(false); s.breakHead = s.breakCount = 0; s.brokenSeen.clear(); s.hurtAt.clear(); s.hurtHead = s.hurtCount = 0;
    s.soundHead = s.soundCount = 0; s.soundLastTick.fill(0);
    s.laserHead = s.laserCount = 0; s.laserGrace.clear(); s.floorGrace.clear(); s.platformsScanned = false;
    if (s.client) { s.switchOpHead = s.switchOpCount = 0; }
    for (auto& l : s.lifts) l.sector = -1;
    s.doors.clear(); s.reopen.clear();
    note("world_sync_active", "\"active\":%s", on ? "true" : "false");
}
bool isActive() { return s.installed && s.active; }
// ---- No pause in co-op (Esc menu, inventory screen) and no slowed game under the weapon wheel (Q). The gameplay case of GameInstance::Tick
// skips the whole world tick while a menu is open: the Esc menu stack (depth 0xa3d58c > 0: ja at 0x1b6ffb; current menu 0xae9970 != 0: jne at
// 0x1b7009 - this is what the Esc menu sets), and while the inventory screen
// (kexSlaveInventoryScreenLocal 0xa43f30, Shift; vt+0x10 = byte +0x1b0) is open: it ticks only the screen (vt+0x30), then jmp 0x1b765a at
// 0x1b6fef. The weapon wheel (cvar ww_slow 0xaf67d0, "Slows time while weapon wheel is open", default 1) lowers the engine rate through
// 0x9f590 (0x2117f6; je at 0x2117f4 skips it when ww_slow is 0). With two machines that meant one world standing still or slow while the
// other ran on (desync). While the world sync is active the branches are bypassed: menu / screen / wheel still work, the world runs on;
// the local player's input is neutral while the menu or the inventory screen is open (host/client uiCapture).
// GI+0x20c (jne 0x1b7213 at 0x1b6fb8) = a modal window of the level itself (the exit box "Will you travel to ...?", story plaques), opened
// by GI vtable +0xc8 = 0x1b19d0, closed by +0xd0 = 0x1b1a40. That jne is NOT patched: the branch it leads to is what drives the window every
// tick (0x1b7233..0x1b739f: its text "travel to <map>" into window+0xa0, then 0x2097d0 = the window's own tick: buttons, input) - skipped,
// the plaque stood empty without buttons (friend run 2026-11-13 evening). Instead tickGame() runs the native GameInstance::Tick a second
// time in such a frame with GI+0x20c cleared: that pass ticks the world. The trigger that opened the window (the player still stands in the
// exit sector) asks again in it: hookLevelWindow ignores that. The second pass also advances the tick counter GI+0x210 (taken back) and
// the random generator 0x1e91b0 (harmless: the host decides everything that matters).
struct BytePatch { std::uint32_t rva; std::array<Byte, 6> stock; std::size_t size; std::array<Byte, 6> nop; };
constexpr BytePatch NoPausePatches[] = {
    {0x1b6fef, {0xe9, 0x66, 0x06, 0x00, 0x00, 0x00}, 5, {0x0f, 0x1f, 0x44, 0x00, 0x00, 0x00}},  // jmp past the world -> 5-byte nop
    {0x2117f4, {0x74, 0x26, 0x00, 0x00, 0x00, 0x00}, 2, {0xeb, 0x26, 0x00, 0x00, 0x00, 0x00}},  // je (ww_slow off) -> jmp: never slowed
    {0x1b6ffb, {0x0f, 0x87, 0x59, 0x06, 0x00, 0x00}, 6, {0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00}},  // ja (menu stack depth > 0) -> nop
    {0x1b7009, {0x0f, 0x85, 0x4b, 0x06, 0x00, 0x00}, 6, {0x66, 0x0f, 0x1f, 0x44, 0x00, 0x00}},  // jne (a menu is current) -> nop
};
bool noPauseOn = false;
void setNoPause(bool on) {
    if (!s.base || on == noPauseOn) return;
    for (const auto& p : NoPausePatches) {   // all or nothing: every site must hold exactly the expected bytes first
        const auto& expect = on ? p.stock : p.nop;
        if (!std::equal(expect.begin(), expect.begin() + p.size, s.base + p.rva)) { note("world_nopause_skipped", "\"rva\":%u,\"on\":%s", p.rva, on ? "true" : "false"); return; }
    }
    for (const auto& p : NoPausePatches) {
        DWORD old = 0;
        if (!VirtualProtect(s.base + p.rva, p.size, PAGE_EXECUTE_READWRITE, &old)) { note("world_nopause_skipped", "\"rva\":%u,\"reason\":\"protect\"", p.rva); return; }
        std::memcpy(s.base + p.rva, (on ? p.nop : p.stock).data(), p.size);
        VirtualProtect(s.base + p.rva, p.size, old, &old);
        FlushInstructionCache(GetCurrentProcess(), s.base + p.rva, p.size);
    }
    noPauseOn = on;
    note("world_nopause", "\"on\":%s", on ? "true" : "false");
}
bool noPauseActive() { return noPauseOn; }
// GI vtable +0xc8 (0x1b19d0): opens a modal window of the level. In the world pass under an open window (co-op) its trigger asks again:
// ignored there, the open window keeps its buttons. Outside that pass it is left alone (the window's "Yes" goes through it).
const std::uint32_t LevelWindowRva = 0x1b19d0;
const std::array<Byte, 16> LevelWindowPrefix{0x48, 0x83, 0xec, 0x28, 0x33, 0xc0, 0x4c, 0x8b, 0xd9, 0x89, 0x41, 0x40, 0x48, 0x89, 0x41, 0x78};
void __fastcall hookLevelWindow(void* gi) {
    auto* original = reinterpret_cast<void(__fastcall*)(void*)>(s.levelWindow);
    if (!original) return;
    // Only in the world pass: the window's own "Yes" calls this too while it is open (then it must work: friend run smoke, Enter refused).
    if (thread() && s.windowWorldPass) {
        if (++s.windowSkips % 300 == 1) note("world_level_window_reopen_skipped", "\"total\":%llu", s.windowSkips);
        return;
    }
    if (thread() && ++s.windowLogged <= 30) note("world_level_window_open", "\"no_pause\":%s", noPauseOn ? "true" : "false");
    original(gi);
}
// The native GameInstance::Tick, once more with the world when a level window holds it (see above): co-op, gameplay state 3, no pending
// state change. Host and client call this instead of the original Tick.
void tickGame(void (*original)(void*), void* gi) {
    // Only when the window was open BEFORE this tick: in the tick that opens it the world already ran (one local player update per tick).
    static const bool off = [] { char v[4]{}; return GetEnvironmentVariableA("PSE_DEBUG_NO_WINDOW_PASS", v, sizeof(v)) > 0 && v[0] == '1'; }(); // test: stock behaviour
    const bool held = !off && gi && read<Byte>(gi, 0x20c);
    original(gi);
    if (!held || !noPauseOn || !thread() || read<int>(gi, 0x24) != 3 || read<int>(gi, 0x28) != 0 || !read<Byte>(gi, 0x20c)) return;
    auto* window = static_cast<Byte*>(gi) + 0x20c;
    // The world code sets the "menus follow the mouse" byte 0xaec394 (0x1fd9e9, 0x21d063, 0x22f136 ...); the window then took its selection
    // from the cursor every tick and lost the one made with the keys (LEFT, then Enter did nothing): kept as the window left it.
    auto* mouseMode = s.base + 0xaec394; const Byte mouseBefore = *mouseMode;
    s.windowWorldPass = true; *window = 0;
    original(gi);
    *mouseMode = mouseBefore;
    if (read<int>(gi, 0x24) == 3 && read<int>(gi, 0x28) == 0) *window = 1; // unless that pass started a state change
    --*reinterpret_cast<int*>(static_cast<Byte*>(gi) + 0x210);
    s.windowWorldPass = false;
    if (++s.windowPasses % 600 == 1) note("world_level_window_world_pass", "\"passes\":%llu", s.windowPasses);
}
// A menu or screen over the game that used to stop the world (see above): the local player stands still behind it.
bool menuOpen(const void* instance) {
    if (!s.base) return false;
    // Not GI+0x20c: a window of the level (the exit box) takes its choice from the local player's commands, neutral input left it deaf.
    (void)instance;
    return read<int>(s.base + 0xa3d58c) > 0 || read<void*>(s.base + 0xae9970) || read<Byte>(s.base + 0xa43f30, 0x1b0);
}
bool popMover(Mover& out) {
    if (!s.installed || !s.count) return false;
    out = s.movers[s.head]; s.head = (s.head + 1) % QueueCap; --s.count;
    return true;
}
int popBreak() {
    if (!s.installed || !s.breakCount) return -1;
    const int id = s.breakQueue[s.breakHead]; s.breakHead = (s.breakHead + 1) % s.breakQueue.size(); --s.breakCount;
    return id;
}
bool applyBreak(int id) {
    ForeignScope foreign;
    if (!thread() || !s.installed || !s.damage || !s.active || id < 0 || s.brokenSeen.count(id)) return false;
    s.brokenSeen[id] = s.ticks;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) {
        if (isPuppet(a) || read<Byte*>(a) == s.base + AiVtable || read<int>(a, 0x180) != id || read<std::int16_t>(a, 0x17a) <= 0) return false;
        target = a; return true;
    });
    if (!target) { note("world_break_missing", "\"id\":%d", id); return false; }
    // The host broke it, so it is a breakable; Damage refuses an actor without "shootable" (+0x16c & 0x20), which a vase of a level loaded
    // a moment ago by a rejoining client did not have yet (smoke_r13) - set it for this one native hit.
    if (!(read<unsigned>(target, 0x16c) & 0x20u)) *reinterpret_cast<unsigned*>(target + 0x16c) |= 0x20u;
    s.replaying = true;
    reinterpret_cast<DamageFn>(s.damage)(target, nullptr, 0, 30000);
    s.replaying = false;
    const bool alive = read<std::int16_t>(target, 0x17a) > 0;
    note("world_break_applied", "\"id\":%d,\"alive_after\":%s,\"flags\":%u", id, alive ? "true" : "false", read<unsigned>(target, 0x16c));
    // Right after a (re)join loads the level the object may not take damage yet (seen: a resent vase stayed whole): try again later.
    if (alive && s.client) { s.brokenSeen.erase(id); auto& r = s.breakRetry[id]; if (r < 10) ++r; else s.breakRetry.erase(id); }
    else s.breakRetry.erase(id);
    return true;
}
void retryBreaks() {
    if (!thread() || !s.installed || !s.client || !s.active || s.breakRetry.empty() || s.ticks % 30) return;
    std::vector<int> ids; for (const auto& [id, n] : s.breakRetry) ids.push_back(id);
    for (const int id : ids) if (!applyBreak(id)) s.breakRetry.erase(id); // missing now: nothing left to break
}
ScriptCall popScript() {
    if (!s.installed || !s.scriptCount) return {};
    const auto c = s.scriptQueue[s.scriptHead]; s.scriptHead = (s.scriptHead + 1) % s.scriptQueue.size(); --s.scriptCount;
    return c;
}
float floorAt(float x, float y, float z, int sector);
int findSector(float x, float y, float z);
// Игрока ставят туда, где стоял запустивший сцену: ближайшая валидная точка вокруг (сетка 64) на близких высотах, родная перелинковка сектора.
bool gatherTo(Byte* actor, float x, float y, float z) {
    int sector = findSector(x, y, z); float tx = x, ty = y, pz = z;
    for (int ring = 1; ring <= 6 && sector < 0; ++ring)
        for (int dx = -ring; dx <= ring && sector < 0; ++dx)
            for (int dy = -ring; dy <= ring && sector < 0; ++dy) {
                if (std::abs(dx) != ring && std::abs(dy) != ring) continue;
                for (float dz : {0.0f, 64.0f, -64.0f, 128.0f, -128.0f}) {
                    const int sc = findSector(x + dx * 64.0f, y + dy * 64.0f, z + dz);
                    if (sc >= 0) { sector = sc; tx = x + dx * 64.0f; ty = y + dy * 64.0f; pz = z + dz; break; }
                }
            }
    if (sector < 0) return false;
    return teleport(actor, tx, ty, floorAt(tx, ty, pz, sector), sector);
}
bool applyScript(int num, Byte* instigator, const ScriptCall* from) {
    ForeignScope foreign;
    if (!thread() || !s.installed || !s.script || num <= 0 || num >= 256 || !isPuppet(instigator)) return false;
    if (s.scriptTick[num] && s.ticks - s.scriptTick[num] < 180) { note("script_skipped", "\"num\":%d,\"reason\":\"already_started_here\"", num); return false; }
    if (isScene(num)) {
        if (s.sceneDone[num]) { note("script_skipped", "\"num\":%d,\"reason\":\"scene_already_played\"", num); return false; }
        s.sceneDone[num] = true;
        if (from && from->pos) {
            const float dx = from->x - read<float>(instigator, 0x18), dy = from->y - read<float>(instigator, 0x1c), dz = from->z - read<float>(instigator, 0x20);
            if (dx * dx + dy * dy > 400.0f * 400.0f || std::fabs(dz) > 200.0f) {
                const bool ok = gatherTo(instigator, from->x, from->y, from->z);
                note("script_gather", "\"num\":%d,\"ok\":%s,\"to\":[%.1f,%.1f,%.1f]", num, ok ? "true" : "false", from->x, from->y, from->z);
                if (!ok) return false; // без места рядом со сценой её не играют: лучше пропустить, чем чёрный экран
            }
        }
    }
    s.scriptTick[num] = s.ticks;
    s.replaying = true;
    reinterpret_cast<ScriptFn>(s.script)(num, instigator, 0.0f);
    s.replaying = false;
    note("script_applied", "\"num\":%d", num);
    return true;
}
void debugScript(Byte* instigator) {
    if (!thread() || !s.installed || !s.script || s.debugScriptNum <= 0 || !isPuppet(instigator)) return;
    const int num = s.debugScriptNum; s.debugScriptNum = -1;
    note("script_debug_trigger", "\"num\":%d", num);
    s.forceRoot = true; hookScript(num, instigator, 0.0f); s.forceRoot = false; // как пересечение триггера игроком
}
std::uint32_t popAchievements() { const auto v = s.achLocal; s.achLocal = 0; return v; }
bool applyAchievement(unsigned ordinal) {
    if (!thread() || !s.installed || !s.ach || ordinal >= AchKey.size() || (s.achSeen >> ordinal & 1)) return false;
    s.achSeen |= 1u << ordinal;
    auto* service = read<void*>(s.base, AchServiceRva);
    bool done = s.achDryRun;
    if (!s.achDryRun && service) {
        s.replaying = true;
        __try { nativeAchievement(service, AchKey[ordinal], 0); done = true; } __except (EXCEPTION_EXECUTE_HANDLER) { done = false; }
        s.replaying = false;
    }
    note("ach_applied", "\"key\":\"%s\",\"ordinal\":%u,\"native\":%s,\"dry_run\":%s", AchKey[ordinal], ordinal, done && !s.achDryRun ? "true" : "false", s.achDryRun ? "true" : "false");
    return true;
}
void debugAchievement() {
    if (!thread() || !s.installed || !s.ach || !s.achDryRun || s.debugAch < 0 || s.debugAch >= static_cast<int>(AchKey.size())) return; // только в dry-run: тест никогда не трогает настоящий Steam
    const int ord = s.debugAch; s.debugAch = -1;
    note("ach_debug_trigger", "\"ordinal\":%d", ord);
    auto* service = read<void*>(s.base, AchServiceRva);
    hookAch(service, AchKey[ord], 0); // как вызов из эмиттера игры: уйдёт второй стороне
}

bool applyMover(const Mover& m) {
    ForeignScope foreign;
    if (!thread() || !s.installed || m.cls >= ClassRva.size()) return false;
    auto* sector = sectorAt(m.sector);
    if (!sector) { note("world_mover_invalid", "\"sector\":%d", m.sector); return false; }
    if (read<Byte>(sector, 0x14) & 4) {
        if (s.client && (m.reopen || (m.cls == ClassDoor && reversibleDoor(m.type)))) {
            // Host's door bounced back up OR a timed/reversible door was pressed again right after host's closed while ours is still closing.
            const auto d = s.doors.find(m.sector);
            const bool closing = d != s.doors.end() && d->second.falling;
            if (closing) {
                s.reopen[m.sector] = {m.type, s.ticks + 300};
                note("world_door_reopen_received", "\"sector\":%d,\"type\":%u,\"closing_here\":true,\"reopen_flag\":%s", m.sector, m.type, m.reopen ? "true" : "false");
                return false;
            }
            if (m.reopen) {
                note("world_door_reopen_received", "\"sector\":%d,\"type\":%u,\"closing_here\":false,\"reopen_flag\":true", m.sector, m.type);
                return false;
            }
        }
        if (m.cls == ClassLiftImmediate && startIdleLift(m.sector)) return true; // the other player's lift is moving: start our waiting one too
        ++s.busySkips; note("world_mover_busy", "\"class\":\"%s\",\"type\":%u,\"sector\":%d", ClassName[m.cls], m.type, m.sector); return false;
    }
    if (m.reopen && !s.client) return false;
    s.replaying = true;
    void* r = s.spawn(s.base + FactoryRva, reinterpret_cast<const char*>(s.base + ClassRva[m.cls]), m.type, m.sector);
    s.replaying = false;
    if (r) trackDoor(m.cls, m.type, m.sector);
    if (!s.client && r) {
        noteSectorMoved(m.sector);
        // EnterSectorSpecial (0x1beb81) pairs ResetWallSwitchFromTag(ev->tag + 1) with SpawnMover("kexSlaveMoverFloor", 23, sector)
        // and exits early once sector->flags & 4 is set. When a client triggers a type 23 plate, ReqMover arrives before the host-mirrored
        // body enters the sector; invoke ResetWallSwitchFromTag(tag + 1) through hookResetSwitch so the tag+1 switch resets and broadcasts.
        if (m.cls == ClassFloor && m.type == 23 && s.resetSwitch) {
            const int evIdx = read<int>(sector, 0x30);
            auto* evs = read<Byte*>(s.base, EventsRva);
            const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
            if (evs && evIdx >= 0 && static_cast<std::uint64_t>(evIdx) < nEv && nEv < 20000) {
                const Byte* ev = evs + static_cast<std::size_t>(evIdx) * 8;
                if (read<std::int16_t>(ev) == 23) {
                    const int tag = read<std::int16_t>(ev, 4);
                    if (tag >= 0) reinterpret_cast<void(__fastcall*)(int)>(s.base + ResetSwitchRva)(tag + 1);
                }
            }
        }
    }
    watchSector(m.sector);
    ++s.appliedMovers;
    const auto p = probe(m.sector);
    note("world_mover_applied", "\"class\":\"%s\",\"type\":%u,\"sector\":%d,\"spawned\":%s,\"flags\":%u,\"floor_d\":%.3f,\"ceiling_d\":%.3f", ClassName[m.cls], m.type, m.sector, r ? "true" : "false", p.flags, p.floorD, p.ceilingD);
    return r != nullptr;
}

bool applyKeys(Byte* player, Byte* puppet, std::uint16_t mask) {
    ForeignScope foreign;
    if (!thread() || !s.installed || !player) return false;
    mask &= 0xf;
    for (int bit = 0; bit < 4; ++bit) {
        if (!(mask >> bit & 1) || (read<std::uint16_t>(player, 0x98) >> bit & 1)) continue;
        bool viaTouch = false;
        if (Byte* actor = puppet ? findKeyActor(bit) : nullptr) {
            s.replaying = true;
            s.keyTouch(actor, puppet); // нативно: бит, звук, надпись, вспышка, Remove()
            s.replaying = false;
            viaTouch = (read<std::uint16_t>(player, 0x98) >> bit & 1) != 0;
        }
        if (!viaTouch) *reinterpret_cast<std::uint16_t*>(player + 0x98) = static_cast<std::uint16_t>(read<std::uint16_t>(player, 0x98) | (1u << bit));
        note("world_key_applied", "\"bit\":%d,\"via_touch\":%s,\"keys\":%u", bit, viaTouch ? "true" : "false", read<std::uint16_t>(player, 0x98));
    }
    return true;
}

SectorProbe probe(int sector) {
    SectorProbe p;
    auto* sec = sectorAt(sector);
    if (!sec) return p;
    p.valid = true; p.flags = read<std::uint16_t>(sec, 0x14);
    if (auto* f = read<Byte*>(sec, 0x68)) p.floorD = read<float>(f, 0x18);
    if (auto* c = read<Byte*>(sec, 0x70)) p.ceilingD = read<float>(c, 0x18);
    return p;
}

void debugSpawn() {
    if (!thread() || !s.installed || s.debugCls < 0 || s.debugCls >= static_cast<int>(ClassRva.size())) return;
    const auto cls = s.debugCls; s.debugCls = -1;
    if (s.debugSector < -1) { // auto/auto2: первая/вторая обычная дверь (type 1) карты
        const int want = s.debugSector == -2 ? 0 : 1; int seen = 0;
        const auto nev = read<std::uint64_t>(s.base, 0xa459d0);
        auto* ev = read<Byte*>(s.base, 0xa459c8);
        s.debugSector = -1;
        for (std::uint64_t i = 0; ev && i < nev; ++i) if (read<std::int16_t>(ev + i * 8) == 1 && seen++ == want) { s.debugSector = read<std::int16_t>(ev + i * 8, 2); break; }
    }
    note("world_debug_spawn", "\"class\":%d,\"type\":%d,\"sector\":%d", cls, s.debugType, s.debugSector);
    // Через хук, как вызов из UseWallSpecial: попадёт в очередь и уйдёт второй стороне.
    reinterpret_cast<SpawnFn>(s.base + SpawnRva)(s.base + FactoryRva, reinterpret_cast<const char*>(s.base + ClassRva[cls]), s.debugType, s.debugSector);
}

namespace {
using PointFn = std::uint8_t(__fastcall*)(void*, const float*, float);
using HeightFn = float(__fastcall*)(const float*, void*, std::uint8_t);
using LinkFn = void(__fastcall*)(void*, int);
using ResetFn = void(__fastcall*)(void*);
constexpr std::uint32_t PointRva = 0x1cf540, FloorRva = 0x1a3eb0, CeilingRva = 0x1a4060, LinkRva = 0x1d3d70, ResetRva = 0x1d3e60;
constexpr std::array<Byte, 16> PointPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::array<Byte, 16> FloorPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x0f};
constexpr std::array<Byte, 16> LinkPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48};
constexpr std::array<Byte, 16> ResetPrefix{0x48, 0x8b, 0xd1, 0x48, 0x8b, 0x49, 0x08, 0x48, 0x85, 0xc9, 0x75, 0x19, 0x41, 0xb8, 0x55, 0x00};
bool geometryProfile() { // один раз за процесс: точные байты всех вызываемых функций
    static int ok = -1;
    if (ok < 0) {
        auto same = [&](std::uint32_t rva, const std::array<Byte, 16>& p) { return std::equal(p.begin(), p.end(), s.base + rva); };
        ok = same(PointRva, PointPrefix) && same(FloorRva, FloorPrefix) && same(CeilingRva, FloorPrefix) && same(LinkRva, LinkPrefix) && same(ResetRva, ResetPrefix);
    }
    return ok == 1;
}
}

float floorAt(float x, float y, float z, int sector) {
    auto* sec = sectorAt(sector);
    if (!sec || !geometryProfile()) return NAN;
    const float p[3]{x, y, z};
    return reinterpret_cast<HeightFn>(s.base + FloorRva)(p, sec, 1);
}
int findSector(float x, float y, float z) {
    if (!geometryProfile() || !std::isfinite(x) || !std::isfinite(y)) return -1;
    const bool haveZ = std::isfinite(z);
    const float p[3]{x, y, haveZ ? z : 0.0f};
    int best = -1;
    float bestDist = 1e30f;
    for (std::uint64_t i = 0; i < sectorCount() && i < 8192; ++i) {
        auto* sec = sectorAt(static_cast<std::int64_t>(i));
        if (!sec || reinterpret_cast<PointFn>(s.base + PointRva)(sec, p, 0) != 1) continue;
        if (!haveZ) return static_cast<int>(i);
        // Mode 0 evaluates this sector's own floor/ceiling without following vertical portals (keeps room-over-room and water layers distinct).
        const float fl = reinterpret_cast<HeightFn>(s.base + FloorRva)(p, sec, 0);
        const float ce = reinterpret_cast<HeightFn>(s.base + CeilingRva)(p, sec, 0);
        if (!std::isfinite(fl) || !std::isfinite(ce)) {
            if (best < 0) best = static_cast<int>(i);
            continue;
        }
        const float probeZ = z + 4.0f;
        if (probeZ >= fl && probeZ <= ce) return static_cast<int>(i);
        const float dist = z < fl ? (fl - z) : (z > ce ? (z - ce) : 0.0f);
        if (dist < bestDist) { bestDist = dist; best = static_cast<int>(i); }
    }
    return best;
}
bool teleport(Byte* a, float x, float y, float z, int sector) {
    if (!thread() || !s.installed || !a || !geometryProfile() || !std::isfinite(x + y + z)) return false;
    auto* sec = sectorAt(sector);
    if (!sec) return false;
    const float p[3]{x, y, z};
    if (reinterpret_cast<PointFn>(s.base + PointRva)(sec, p, 0) != 1) return false;
    const float floor = reinterpret_cast<HeightFn>(s.base + FloorRva)(p, sec, 1), ceiling = reinterpret_cast<HeightFn>(s.base + CeilingRva)(p, sec, 1);
    if (!std::isfinite(floor) || !std::isfinite(ceiling) || !(floor < ceiling)) return false;
    *reinterpret_cast<float*>(a + 0x18) = x; *reinterpret_cast<float*>(a + 0x1c) = y; *reinterpret_cast<float*>(a + 0x20) = z;
    if (read<int>(a, 0x3c) != sector) {
        reinterpret_cast<LinkFn>(s.base + LinkRva)(a, sector);
        if (read<int>(a, 0x3c) != sector) note("world_teleport_link_mismatch", "\"want\":%d,\"have\":%d", sector, read<int>(a, 0x3c));
    }
    *reinterpret_cast<float*>(a + 0x11c) = floor; *reinterpret_cast<float*>(a + 0x120) = ceiling;
    reinterpret_cast<ResetFn>(s.base + ResetRva)(a + 0x50);
    // The body arrives standing: no momentum is carried over (the engine's own OnDamaged zeroes the same Vec3 at +0xe0). Without this the fall
    // speed kept growing while the pose kept pulling a body down a lift shaft back up, and the landing at the bottom killed it (-303).
    *reinterpret_cast<float*>(a + 0xe0) = 0.0f; *reinterpret_cast<float*>(a + 0xe4) = 0.0f; *reinterpret_cast<float*>(a + 0xe8) = 0.0f;
    return true;
}
void debugTeleport(Byte* actor) {
    if (!thread() || !s.installed || !s.debugTeleportOn || !actor) return;
    s.debugTeleportOn = false;
    float probeZ = std::isfinite(s.debugTz) ? s.debugTz : read<float>(actor, 0x20);
    float tx = s.debugTx, ty = s.debugTy;
    int sector = findSector(tx, ty, probeZ);
    if (sector < 0 && std::isfinite(s.debugTz)) {   // z задан: ближайшая валидная точка вокруг цели (сетка 64, до 640) и на близких высотах
        for (int ring = 1; ring <= 10 && sector < 0; ++ring)
            for (int dx = -ring; dx <= ring && sector < 0; ++dx)
                for (int dy = -ring; dy <= ring && sector < 0; ++dy) {
                    if (std::abs(dx) != ring && std::abs(dy) != ring) continue;
                    for (float dz : {0.0f, 64.0f, -64.0f, 128.0f, -128.0f, 256.0f, -256.0f}) {
                        const int sc = findSector(s.debugTx + dx * 64.0f, s.debugTy + dy * 64.0f, s.debugTz + dz);
                        if (sc >= 0) { sector = sc; tx = s.debugTx + dx * 64.0f; ty = s.debugTy + dy * 64.0f; probeZ = s.debugTz + dz; break; }
                    }
                }
    }
    const float floor = sector >= 0 ? floorAt(tx, ty, probeZ, sector) : NAN;
    const bool ok = sector >= 0 && teleport(actor, tx, ty, floor, sector);
    if (ok) { *reinterpret_cast<float*>(actor + 0x38) = s.debugTyaw; reinterpret_cast<ResetFn>(s.base + ResetRva)(actor + 0x78); }
    note("world_debug_teleport", "\"ok\":%s,\"sector\":%d,\"floor\":%.1f,\"x\":%.1f,\"y\":%.1f,\"yaw\":%.3f", ok ? "true" : "false", sector, floor, tx, ty, s.debugTyaw);
}

// Test: PSE_DEBUG_GO_WEAPON=<world tick> (host) / PSE_DEBUG_GO_WEAPON_CLIENT=<tick> (client: the stock pickup, a control) - own player stands on the first map weapon pickup whose weapon it does not own yet (its
// touch then goes through the P16 weapon hook: grant + the host's own pickup notice). Weapon number = definition +0x128, owned[] = Player +0xcc.
void debugGoWeapon(Byte* actor, unsigned long long tick) {
    char v[16]{}; static bool done = false; // value: 1 = at world tick 260, N > 1 = at world tick N
    if (done || !thread() || !s.installed || !actor || !GetEnvironmentVariableA(s.client ? "PSE_DEBUG_GO_WEAPON_CLIENT" : "PSE_DEBUG_GO_WEAPON", v, sizeof(v))) return;
    const auto at = std::strtoull(v, nullptr, 10); if (!at || tick < (at == 1 ? 259 : at)) return;
    done = true;
    auto* player = read<Byte*>(actor, 0x1b8);
    bool found = false;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + WeaponVtable || read<Byte>(a, 0x40)) return false;
        const auto* def = read<Byte*>(a, 0x170);
        const int weapon = def ? read<int>(def, 0x128) : -1;
        if (weapon < 1 || weapon >= 8 || (player && read<Byte>(player, 0xcc + weapon))) return false;
        const int sector = read<int>(a, 0x3c);
        const bool ok = sector >= 0 && teleport(actor, read<float>(a, 0x18), read<float>(a, 0x1c), read<float>(a, 0x20), sector);
        note("world_debug_go_weapon", "\"id\":%d,\"weapon\":%d,\"ok\":%s,\"sector\":%d", read<int>(a, 0x180), weapon, ok ? "true" : "false", sector);
        found = true; return true;
    });
    if (!found) note("world_debug_go_weapon", "\"found\":false");
}

void debugKillEnemy() {
    if (!thread() || !s.installed || s.debugKill < 0) return;
    const int id = s.debugKill; s.debugKill = -1;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != id) return false;
        // Тот же вызов, что и в P7: generic Damage(actor, source, type, amount); виртуальная реакция ИИ (смерть) идёт из него.
        static const short amount = [] { char v[8]{}; return static_cast<short>(GetEnvironmentVariableA("PSE_DEBUG_KILL_AMOUNT", v, sizeof(v)) ? std::clamp(std::atoi(v), 1, 30000) : 100); }();
        static const bool byHost = [] { char v[4]{}; return GetEnvironmentVariableA("PSE_DEBUG_KILL_BY_HOST", v, sizeof(v)) > 0 && v[0] == '1'; }(); // the host's player is the killer (kill table)
        reinterpret_cast<void(__fastcall*)(void*, void*, int, short)>(s.base + 0x1a1370)(a, byHost ? localPuppet() : nullptr, 0, amount); // PSE_DEBUG_KILL_AMOUNT: less = only wounded
        note("world_debug_kill", "\"id\":%d,\"hp\":%d,\"ai\":%d", id, read<std::int16_t>(a, 0x17a), read<int>(a, 0x1b8));
        return true;
    });
}

void debugCensusOnFile() {
    static bool done = false;
    if (done || !thread() || !s.installed) return;
    char file[400]{};
    if (!GetEnvironmentVariableA("PSE_DEBUG_CENSUS_FILE", file, sizeof(file)) || GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    done = true;
    census("fight");
}

void debugPullEnemy(Byte* anchor) {
    static int id = -1; static float dist = 300; static bool read_env = false;
    if (!read_env) { read_env = true; char v[48]{}; if (GetEnvironmentVariableA("PSE_DEBUG_PULL_ENEMY", v, sizeof(v))) { int i = -1; float d = 300; const int n = sscanf_s(v, "%d,%f", &i, &d); if (n >= 1) { id = i; dist = n >= 2 ? d : 300.0f; } } }
    if (!thread() || !s.installed || id < 0 || !anchor) return;
    char file[400]{}; // PSE_DEBUG_PULL_FILE: ждать, пока смоук не создаст файл (иначе враг ставится сразу)
    if (GetEnvironmentVariableA("PSE_DEBUG_PULL_FILE", file, sizeof(file)) && GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    const int want = id; id = -1;
    const float yaw = read<float>(anchor, 0x38);
    const int sector = read<int>(anchor, 0x3c);
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != want) return false;
        // Дальше всего перед игроком, где точка ещё в его секторе (сектор — не коридор до арки, а комната вокруг старта).
        for (float d = dist; d >= 60.0f; d -= 30.0f) {
            const float x = read<float>(anchor, 0x18) + d * std::sin(yaw), y = read<float>(anchor, 0x1c) + d * std::cos(yaw);
            const float floor = floorAt(x, y, read<float>(anchor, 0x20), sector);
            if (!std::isfinite(floor) || !teleport(a, x, y, floor, sector)) continue;
            note("world_debug_pull_enemy", "\"id\":%d,\"ok\":true,\"sector\":%d,\"dist\":%.0f,\"to\":[%.1f,%.1f,%.1f]", want, sector, d, x, y, floor);
            return true;
        }
        note("world_debug_pull_enemy", "\"id\":%d,\"ok\":false,\"sector\":%d", want, sector);
        return true;
    });
}

// Тест (клиент): PSE_DEBUG_HIT_CLIENT="номер врага,урон" + PSE_DEBUG_HIT_FILE — когда файл появится, свой игрок «попадает» во врага карты тем же
// нативным Damage, что и выстрел (через перехват: у клиента урон не наносится, а уходит хосту).
void debugHit(Byte* own) {
    static int id = -1, amount = 0; static bool readEnv = false;
    if (!readEnv) { readEnv = true; char v[48]{}; if (GetEnvironmentVariableA("PSE_DEBUG_HIT_CLIENT", v, sizeof(v)) && sscanf_s(v, "%d,%d", &id, &amount) != 2) id = -1; }
    if (!thread() || !s.installed || !s.client || id < 0 || !own) return;
    char file[400]{};
    if (GetEnvironmentVariableA("PSE_DEBUG_HIT_FILE", file, sizeof(file)) && GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    const int want = id; id = -1;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != want) return false; target = a; return true; });
    const int before = target ? read<std::int16_t>(target, 0x17a) : 0;
    if (target) reinterpret_cast<DamageFn>(s.base + DamageRva)(target, own, 0, static_cast<short>(amount));
    note("world_debug_hit", "\"id\":%d,\"found\":%s,\"hp_before\":%d,\"hp_after\":%d,\"queued\":%zu", want, target ? "true" : "false", before, target ? static_cast<int>(read<std::int16_t>(target, 0x17a)) : 0, s.hitCount);
}
void debugKeys(Byte* player) {
    if (!thread() || !s.installed || !player || s.debugKeyBits == 0) return;
    const auto bits = s.debugKeyBits; s.debugKeyBits = 0;
    *reinterpret_cast<std::uint16_t*>(player + 0x98) = static_cast<std::uint16_t>(read<std::uint16_t>(player, 0x98) | bits);
    note("world_debug_key", "\"bits\":%u,\"keys\":%u", bits, read<std::uint16_t>(player, 0x98));
}

bool replicaActive() { return replicaOn(); }
void prepareHud() { if (thread() && s.installed) installHudSinks(); }

void setFriendlyFire(bool on) { s.friendlyFire = on; }

void setOwnPlayer(Byte* actor) {
    if (!thread() || !s.installed || !s.client) return;
    s.ownActor = s.active ? actor : nullptr;
}

bool applyHostHealth(Byte* a, int hostHp, bool silent) {
    if (!thread() || !s.installed || !s.client || !s.active || !a) return false;
    hostHp = std::clamp(hostHp, -32768, 32767);
    const int cur = read<std::int16_t>(a, 0x17a);
    if (cur == hostHp) return false;
    if (cur <= 0) return false; // уже мёртв: оживляет только респаун (P16), не снимок здоровья
    if (!silent && hostHp < cur) {
        // Нативный урон: красная вспышка экрана, звук, анимация боли/смерти. Количество = разница с хостом.
        s.hostDamage = true;
        reinterpret_cast<DamageFn>(s.damage)(a, nullptr, 0, static_cast<short>(std::min(cur - hostHp, 32767)));
        s.hostDamage = false;
        ++s.hostHits;
    }
    const int after = read<std::int16_t>(a, 0x17a);
    if (after > 0 && hostHp > 0 && after != hostHp) *reinterpret_cast<std::int16_t*>(a + 0x17a) = static_cast<std::int16_t>(hostHp); // броня/лечение: число хоста главнее
    if (hostHp <= 0 && after > 0) { // хост считает игрока мёртвым: добить нативно (смерть, не запись -1)
        s.hostDamage = true;
        reinterpret_cast<DamageFn>(s.damage)(a, nullptr, 0, static_cast<short>(std::min(after + 1, 32767)));
        s.hostDamage = false;
    }
    note("world_own_health", "\"host\":%d,\"before\":%d,\"after\":%d,\"silent\":%s,\"hits\":%llu", hostHp, cur, static_cast<int>(read<std::int16_t>(a, 0x17a)), silent ? "true" : "false", s.hostHits);
    return true;
}

int collectEnemies(Enemy* out, int max) {
    int n = 0;
    if (!thread() || !s.installed) return 0;
    forEachActor([&](Byte* a, int) {
        if (n >= max) return true;
        if (read<Byte*>(a) != s.base + AiVtable) return false;
        const int id = read<int>(a, 0x180);
        const auto* def = read<Byte*>(a, 0x170);
        const auto* node = read<Byte*>(a, 0x10);
        if (id < 0 || !def || !node || (read<Byte>(a, 0x40) && read<int>(node, 0x40) < 1)) return false; // удалён
        Enemy& e = out[n++];
        e = Enemy{};
        e.id = static_cast<std::uint32_t>(id);
        e.x = read<float>(a, 0x18); e.y = read<float>(a, 0x1c); e.z = read<float>(a, 0x20);
        e.vx = read<float>(a, 0xe0); e.vy = read<float>(a, 0xe4); e.vz = read<float>(a, 0xe8);
        e.yaw = read<float>(a, 0x38);
        e.hp = read<std::int16_t>(a, 0x17a); e.sector = static_cast<std::int16_t>(read<int>(a, 0x3c));
        e.aiState = static_cast<std::uint16_t>(read<int>(a, 0x1b8)); e.frame = static_cast<std::uint16_t>(read<int>(a, 0x178));
        const auto* anim = read<Byte*>(a, 0x108); // анимация - указатель в дефиниции: передаём смещение поля дефиниции
        for (unsigned off = 0x80; off <= 0x200 && anim; off += 8) if (read<Byte*>(def, off) == anim) { e.anim = static_cast<std::uint16_t>(off); break; }
        return false;
    });
    // Актор карты, бывший в мире в прошлый сбор и пропавший теперь — у хоста мир один (переделка, этап 3): враг, разорванный взрывом и убранный в тот же
    // тик, стена или декорация, убранная скриптом, ключ, взятый хостом, — у клиента убирается тот же актор (EvEnemyGone = «актор карты исчез»,
    // любого класса). Не учитываются касаемые предметы (флаг 0x100: оружие, анкхи, артефакты каждый игрок берёт сам; шары — EvPickup; ключи и так
    // общие) и тела игроков. Учёт идёт весь мир (resetWorld).
    if (n < max) {
        const auto round = ++s.enemyRound;
        forEachActor([&](Byte* a, int) {
            const int id = read<int>(a, 0x180);
            const auto* node = read<Byte*>(a, 0x10);
            if (id < 0 || id >= 100000 || isPuppet(a) || !node || (read<Byte>(a, 0x40) && read<int>(node, 0x40) < 1)) return false;
            if ((read<unsigned>(a, 0x16c) & 0x100u) && read<Byte*>(a) != s.base + AiVtable) return false;
            s.enemySeen[id] = round;
            return false;
        });
        for (auto it = s.enemySeen.begin(); it != s.enemySeen.end();) {
            // Gone only after 10 collections in a row without it (~0.5 s): an actor briefly out of every sector list (relinked between sectors, a
            // teleport) is not gone, and a client must never lose an enemy the host still has. A full queue: the rest goes next round.
            if (round - it->second < 10 || s.goneCount >= s.goneQueue.size()) { ++it; continue; }
            s.goneQueue[(s.goneHead + s.goneCount++) % s.goneQueue.size()] = it->first;
            it = s.enemySeen.erase(it);
        }
    }
    return n;
}
int popEnemyGone() {
    if (!s.goneCount) return -1;
    const int id = s.goneQueue[s.goneHead]; s.goneHead = (s.goneHead + 1) % s.goneQueue.size(); --s.goneCount;
    static unsigned logged = 0; if (++logged <= 30) note("world_enemy_gone_sent", "\"id\":%d", id);
    return id;
}
int popPickup() {
    if (!s.pickupCount) return -1;
    const int id = s.pickupQueue[s.pickupHead]; s.pickupHead = (s.pickupHead + 1) % s.pickupQueue.size(); --s.pickupCount;
    static unsigned logged = 0; if (++logged <= 30) note("world_pickup_sent", "\"id\":%d", id);
    return id;
}

namespace {
// Состояние врага хоста на актор клиента: позиция (телепорт при смене сектора), скорость, угол, здоровье, состояние ИИ, анимация.
void steerEnemy(Byte* a, const Enemy& e) {
    if (!std::isfinite(e.x + e.y + e.z + e.yaw + e.vx + e.vy + e.vz)) return;
    const float dx = e.x - read<float>(a, 0x18), dy = e.y - read<float>(a, 0x1c), dz = e.z - read<float>(a, 0x20);
    if (dx * dx + dy * dy + dz * dz > 0.25f) {
        if (read<int>(a, 0x3c) != e.sector) { if (teleport(a, e.x, e.y, e.z, e.sector)) ++s.enemyMoves; }
        else { *reinterpret_cast<float*>(a + 0x18) = e.x; *reinterpret_cast<float*>(a + 0x1c) = e.y; *reinterpret_cast<float*>(a + 0x20) = e.z; ++s.enemyMoves; }
    }
    *reinterpret_cast<float*>(a + 0xe0) = e.vx; *reinterpret_cast<float*>(a + 0xe4) = e.vy; *reinterpret_cast<float*>(a + 0xe8) = e.vz;
    *reinterpret_cast<float*>(a + 0x38) = e.yaw;
    // The host says it is dead and here it is not: the engine's own death (Damage 0x1a1370 at hp <= 0: death animation, no longer shootable,
    // OnDeath). Writing hp alone could leave a walking "phantom" (a vase scorpion stayed alive for the client after the host killed it).
    if (e.hp <= 0 && read<std::int16_t>(a, 0x17a) > 0 && (read<unsigned>(a, 0x16c) & 0x20u)) {
        // (The death event EvEnemyDeath normally comes first; a snapshot collected in the tick of the death can overtake it by a tick.)
        static unsigned logged = 0; if (++logged <= 40) note("world_enemy_death_snapshot", "\"id\":%d,\"host_hp\":%d,\"hp_before\":%d", read<int>(a, 0x180), static_cast<int>(e.hp), static_cast<int>(read<std::int16_t>(a, 0x17a)));
        s.replicaKill = true;
        reinterpret_cast<DamageFn>(s.base + DamageRva)(a, nullptr, 0, static_cast<short>(read<std::int16_t>(a, 0x17a)));
        s.replicaKill = false;
    }
    *reinterpret_cast<std::int16_t*>(a + 0x17a) = e.hp;
    *reinterpret_cast<int*>(a + 0x1b8) = e.aiState;
    if (e.anim != 0xffff) {
        const auto* def = read<Byte*>(a, 0x170);
        Byte* target = def ? read<Byte*>(def, e.anim) : nullptr;
        if (target && read<Byte*>(a, 0x108) != target) reinterpret_cast<std::uint64_t(__fastcall*)(void*, void*)>(s.base + ChangeAnimRva)(a, target);
    }
    ++s.enemyApplies;
}
// Клиент: смерть врага с этим номером на проводе пришла событием меньше 2 с назад (снимки и события идут разными каналами: снимок, отправленный
// до смерти, может быть применён после неё).
bool deadByEvent(std::uint32_t wireId) {
    const auto it = s.enemyDeadAt.find(wireId);
    return it != s.enemyDeadAt.end() && s.ticks - it->second < 120;
}
}
bool popMapReveal() { const bool v = s.mapRevealPending; s.mapRevealPending = false; return v; }
bool applyMapReveal() {
    if (!thread() || !s.installed || !s.client || !s.active) return false;
    auto* automap = s.base + AutomapRva; auto** vt = read<void**>(automap);
    if (!vt || reinterpret_cast<Byte*>(vt) < s.base + 0x482000 || reinterpret_cast<Byte*>(vt) >= s.base + 0x59f000) { note("world_map_reveal", "\"ok\":false"); return false; }
    reinterpret_cast<void(__fastcall*)(void*, std::uint8_t, int)>(vt[2])(automap, 1, 0);
    note("world_map_reveal", "\"ok\":true");
    return true;
}
bool popEnemyHurt(int& id, unsigned& origin) {
    if (!s.hurtCount) return false;
    const auto h = s.hurtQueue[s.hurtHead]; s.hurtHead = (s.hurtHead + 1) % s.hurtQueue.size(); --s.hurtCount;
    id = h.id; origin = h.origin;
    return true;
}
bool applyEnemyHurt(int id) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0) return false;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) { if (isPuppet(a) || read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; target = a; return true; }); // enemy or breakable
    const bool flash = target && read<std::int16_t>(target, 0x17a) > 0 && (read<unsigned>(target, 0x16c) & 0x20u);
    if (flash) { *reinterpret_cast<unsigned*>(target + 0x16c) |= 0x10u; *reinterpret_cast<int*>(target + 0x134) = 1; }
    if (++s.hurtAppliedLogged <= 30) note("world_enemy_hurt_applied", "\"id\":%d,\"found\":%s,\"flash\":%s", id, target ? "true" : "false", flash ? "true" : "false");
    return flash;
}
bool popEnemyDeath(int& id, bool& extreme) {
    if (!s.deathCount) return false;
    const auto d = s.deathQueue[s.deathHead]; s.deathHead = (s.deathHead + 1) % s.deathQueue.size(); --s.deathCount;
    id = d.id; extreme = d.extreme;
    return true;
}
// Клиент: враг погиб у хоста — та же родная смерть здесь и сразу (анимация, звук, OnDeath; «разрывная» — с тем же запасом урона, что решает
// движок в Damage 0x1a1452: здоровье ниже -2 - здоровье дефиниции/16, после неё актор убирает себя сам, как у хоста).
bool applyEnemyDeath(int id, bool extreme) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0) return false;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; target = a; return true; });
    const int hp = target ? read<std::int16_t>(target, 0x17a) : 0;
    const bool kill = target && hp > 0 && (read<unsigned>(target, 0x16c) & 0x20u);
    if (kill) {
        const auto* def = read<Byte*>(target, 0x170);
        const int over = extreme && def ? 3 + (read<std::int16_t>(def, 0x50) >> 4) : 0;
        s.replicaKill = true;
        reinterpret_cast<DamageFn>(s.base + DamageRva)(target, nullptr, 0, static_cast<short>(std::min(hp + over, 32767)));
        s.replicaKill = false;
    }
    s.enemyDeadAt[static_cast<std::uint32_t>(id)] = s.ticks;
    s.enemyHostSeen.erase(static_cast<std::uint32_t>(id)); // not "alive at the host" any more (the check in checkEnemies)
    forgetDynamicAlive(static_cast<std::uint32_t>(id));
    if (++s.deathAppliedLogged <= 60) note("world_enemy_death_applied", "\"id\":%d,\"extreme\":%s,\"found\":%s,\"killed\":%s,\"hp_before\":%d,\"removed\":%s", id, extreme ? "true" : "false",
        target ? "true" : "false", kill ? "true" : "false", hp, target && read<Byte>(target, 0x40) ? "true" : "false");
    return kill;
}
void applyEnemies(const Enemy* in, int count) {
    if (!thread() || !s.installed || !s.client || !s.active || count <= 0) return;
    // Every AI actor of the map by its number (it used to be the first 256 only: the rest were never steered and stood frozen).
    std::unordered_map<std::uint32_t, Byte*> byId; int known = 0;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) == s.base + AiVtable) { byId[static_cast<std::uint32_t>(read<int>(a, 0x180))] = a; ++known; }
        return false;
    });
    s.lastEnemyTick = s.ticks;
    for (int i = 0; i < count; ++i) {
        if (in[i].hp > 0 && deadByEvent(in[i].id)) continue; // a snapshot sent before the death that already arrived here: never "revive" it
        if (in[i].hp > 0) s.enemyHostSeen[in[i].id] = s.ticks; // alive at the host (the check in checkEnemies)
        const auto it = byId.find(in[i].id);
        if (it != byId.end()) steerEnemy(it->second, in[i]);
    }
    if (s.ticks % 120 == 0) note("world_enemy_apply", "\"applied\":%llu,\"moved\":%llu,\"known\":%d,\"batch\":%d", s.enemyApplies, s.enemyMoves, known, count);
}

namespace {
// Снаряды врагов: тип (id в defs/defines.txt) -> указатель на дефиницию (node+8 из таблицы дефиниций 0xaf3350).
constexpr std::uint32_t DefLookupRva = 0x1bb140, SpawnActorRva = 0x1d4780, RemoveRva = 0x1a02b0, DefTableRva = 0xaf3350;
constexpr std::array<Byte, 16> DefLookupPrefix{0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x83, 0x39, 0x00, 0x48, 0x8b};
constexpr std::array<Byte, 16> SpawnActorPrefix{0x48, 0x89, 0x5c, 0x24, 0x20, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x40, 0x48, 0x8b};
constexpr std::array<Byte, 16> RemovePrefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x81, 0xa1, 0x6c, 0x01, 0x00, 0x00, 0x5d, 0xfc, 0xff, 0xff};
// Только снаряды врагов/ловушек; оружие игроков (пламя, бомба Амуна, кобра) каждая сторона считает сама.
constexpr std::array<std::uint16_t, 9> ProjTypes{18, 19, 20, 23, 26, 1008, 1010, 1012, 201};
constexpr std::uint32_t ProjTag = ProjMirrorTag; // метка отражения в Actor+0x180 (у снарядов это поле не занято)
struct ProjDef { void* def{}; std::uint16_t type{}; };
std::array<ProjDef, ProjTypes.size()> projDefs{};
int projDefCount = -1; // -1: ещё не строили
bool projProfile() {
    static int ok = -1;
    if (ok < 0) {
        auto same = [&](std::uint32_t rva, const std::array<Byte, 16>& p) { return std::equal(p.begin(), p.end(), s.base + rva); };
        ok = same(DefLookupRva, DefLookupPrefix) && same(SpawnActorRva, SpawnActorPrefix) && same(RemoveRva, RemovePrefix);
    }
    return ok == 1;
}
void buildProjDefs() {
    if (projDefCount >= 0) return;
    projDefCount = 0;
    if (!projProfile()) { note("world_projectile_profile_mismatch", "\"ok\":false"); return; }
    void* table = read<void*>(s.base, DefTableRva);
    if (!table) { projDefCount = -1; return; }
    for (const auto type : ProjTypes) {
        const int key = type;
        auto* node = reinterpret_cast<Byte*(__fastcall*)(void*, const int*)>(s.base + DefLookupRva)(table, &key);
        if (node) projDefs[projDefCount++] = {node + 8, type};
    }
    note("world_projectile_defs", "\"found\":%d", projDefCount);
}
int projTypeOf(const Byte* a) {
    const void* def = read<void*>(a, 0x170);
    for (int i = 0; i < projDefCount; ++i) if (projDefs[i].def == def) return projDefs[i].type;
    return -1;
}
// Хост: номер на проводе для порождённого во время игры актора (снаряд, враг из вазы, шар) держится за указателем на объект. Движок раздаёт
// объекты убранных акторов заново (очередь на класс), поэтому «тот же указатель» — ещё не «тот же актор»: тот же номер остаётся, только если
// совпали узел актора, тип и он не оказался вдруг далеко от места прошлого сбора. Иначе у клиента отражение нового актора считалось старым
// (в том числе «уже взорвавшимся здесь» снарядом — и не ставилось вовсе).
struct HostId { std::uint32_t id{}; std::uint16_t type{}; const Byte* node{}; float x{}, y{}, z{}; };
bool sameIncarnation(const HostId& was, int type, const Byte* node, float x, float y, float z) {
    const float dx = x - was.x, dy = y - was.y, dz = z - was.z;
    return was.type == type && was.node == node && dx * dx + dy * dy + dz * dz <= 512.0f * 512.0f;
}
std::unordered_map<Byte*, HostId> hostProjIds; std::uint32_t nextProjId = 1;
// Хост: кто выпустил снаряд — номер врага на проводе (номер карты или метка порождённого); -1 — не враг (ловушка, никто).
int ownerWireId(Byte* projectile) {
    auto* owner = ownerOf(projectile);
    if (!owner || read<Byte*>(owner) != s.base + AiVtable || read<Byte>(owner, 0x40)) return -1;
    const int id = read<int>(owner, 0x180);
    if (id >= 0 && id < 100000) return id;
    const auto dyn = hostDynamicId(owner);
    return dyn != 0xffffffffu ? static_cast<int>(SphereMirrorTag | dyn) : -1;
}
// Клиент: отражению снаряда врага — тот же владелец, что у хоста (узел врага в +0x148 и ссылка на узел, как ставит движок, 0x1a15d1). Проверка
// столкновений движка пропускает владельца (0x1a7572, 0x1a5959): без него отражение появлялось внутри стрелка и тут же взрывалось об него —
// шар Анубиса «попадал» в самого Анубиса и не летел. Ссылку снимает сам движок при следующем использовании объекта (kexActor::Spawn 0x1a03de).
bool linkOwner(Byte* projectile, Byte* owner) {
    auto* node = owner ? read<Byte*>(owner, 0x10) : nullptr;
    if (!node || read<Byte*>(node, 0x28) != owner || read<Byte*>(projectile, OwnerNodeOffset)) return false;
    *reinterpret_cast<Byte**>(projectile + OwnerNodeOffset) = node;
    _InterlockedIncrement(reinterpret_cast<volatile long*>(node + 0x40));
    return true;
}
void setMirrorOwner(Byte* projectile, int ownerWire) {
    static const bool skip = [] { char v[4]{}; return GetEnvironmentVariableA("PSE_DEBUG_NO_MIRROR_OWNER", v, sizeof(v)) > 0 && v[0] == '1'; }(); // test only: mirrors as before
    if (ownerWire < 0 || skip) return;
    Byte* owner = nullptr;
    forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != ownerWire || read<Byte>(a, 0x40)) return false; owner = a; return true; });
    const bool linked = linkOwner(projectile, owner);
    static unsigned logged = 0; if (++logged <= 30) note("world_projectile_owner", "\"owner\":%d,\"found\":%s,\"linked\":%s", ownerWire, owner ? "true" : "false", linked ? "true" : "false");
}
struct Mirror { std::uint64_t lastSeen{}; bool spawned{}; };
std::unordered_map<std::uint32_t, Mirror> mirrors;  // клиент: id хоста -> когда последний раз виден
std::unordered_map<std::uint32_t, std::uint64_t> deadMirrors; // id, чьё отражение погибло само: до этого тика не ставим заново
void removeActor(Byte* a) { if (!read<Byte>(a, 0x40)) reinterpret_cast<void(__fastcall*)(void*)>(s.base + RemoveRva)(a); }
}

int collectProjectiles(Projectile* out, int max) {
    int n = 0;
    if (!thread() || !s.installed) return 0;
    buildProjDefs();
    if (projDefCount <= 0) return 0;
    std::unordered_map<Byte*, HostId> seen;
    forEachActor([&](Byte* a, int) {
        const int type = projTypeOf(a);
        if (type < 0) return false;
        const auto* node = read<Byte*>(a, 0x10);
        if (!node || (read<Byte>(a, 0x40) && read<int>(node, 0x40) < 1)) return false; // удалён
        const float x = read<float>(a, 0x18), y = read<float>(a, 0x1c), z = read<float>(a, 0x20);
        // Every projectile of the world keeps its number, also one that does not fit into this packet. The walk used to stop at `max`: with
        // more projectiles than that, the ones left out lost their numbers and got new ones a moment later — a second mirror of the same
        // fireball at the client (and its sound) while the first was still flying ("stacking" at busy traps).
        const auto it = hostProjIds.find(a);
        const std::uint32_t id = it != hostProjIds.end() && sameIncarnation(it->second, type, node, x, y, z) ? it->second.id : nextProjId++;
        seen[a] = {id, static_cast<std::uint16_t>(type), node, x, y, z};
        if (n >= max) return false;
        Projectile& p = out[n++];
        p = Projectile{};
        p.id = id; p.type = static_cast<std::uint16_t>(type);
        p.x = x; p.y = y; p.z = z;
        p.vx = read<float>(a, 0xe0); p.vy = read<float>(a, 0xe4); p.vz = read<float>(a, 0xe8);
        p.yaw = read<float>(a, 0x38); p.sector = static_cast<std::int16_t>(read<int>(a, 0x3c));
        const int off = animOffset(a); p.anim = off >= 0 ? static_cast<std::uint16_t>(off) : 0xffff;
        p.owner = ownerWireId(a);
        return false;
    });
    hostProjIds.swap(seen);
    return n;
}

void applyProjectiles(const Projectile* in, int count) {
    if (!thread() || !s.installed || !s.client || !s.active) return;
    buildProjDefs();
    if (projDefCount <= 0) return;
    std::unordered_map<std::uint32_t, Byte*> local;
    forEachActor([&](Byte* a, int) {
        if ((static_cast<std::uint32_t>(read<int>(a, 0x180)) & 0xff000000u) == ProjTag && projTypeOf(a) >= 0) local[static_cast<std::uint32_t>(read<int>(a, 0x180)) & 0x00ffffffu] = a;
        return false;
    });
    for (int i = 0; i < count; ++i) {
        const Projectile& p = in[i];
        if (!std::isfinite(p.x + p.y + p.z + p.vx + p.vy + p.vz + p.yaw) || p.sector < 0) continue;
        auto& mirror = mirrors[p.id];
        mirror.lastSeen = s.ticks;
        auto it = local.find(p.id);
        Byte* a = it != local.end() ? it->second : nullptr;
        if (!a) {
            // A mirror that was here and is gone hit something HERE first (the host's projectile is still flying a little longer): it already
            // exploded once on this screen and is not spawned again ("bursting" trap fireballs). Its id stays dead while the host still sends it.
            if (mirror.spawned) { deadMirrors[p.id] = s.ticks + 90; mirror.spawned = false; continue; }
            auto dead = deadMirrors.find(p.id);
            if (dead != deadMirrors.end()) { if (s.ticks < dead->second) { dead->second = s.ticks + 90; continue; } deadMirrors.erase(dead); }
            const float pos[3]{p.x, p.y, p.z};
            a = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, p.type, pos, p.yaw, p.sector));
            if (!a) continue;
            *reinterpret_cast<int*>(a + 0x180) = static_cast<int>(ProjTag | (p.id & 0x00ffffffu));
            setMirrorOwner(a, p.owner);
            mirror.spawned = true;
            static unsigned spawnedLogged = 0; if (++spawnedLogged <= 60 || spawnedLogged % 200 == 0) note("world_projectile_spawned", "\"id\":%u,\"type\":%u,\"pos\":[%.0f,%.0f,%.0f]", p.id, p.type, p.x, p.y, p.z);
        } else {
            const float dx = p.x - read<float>(a, 0x18), dy = p.y - read<float>(a, 0x1c), dz = p.z - read<float>(a, 0x20);
            if (dx * dx + dy * dy + dz * dz > 16.0f) {
                if (read<int>(a, 0x3c) != p.sector) teleport(a, p.x, p.y, p.z, p.sector);
                else { *reinterpret_cast<float*>(a + 0x18) = p.x; *reinterpret_cast<float*>(a + 0x1c) = p.y; *reinterpret_cast<float*>(a + 0x20) = p.z; }
            }
        }
        *reinterpret_cast<float*>(a + 0xe0) = p.vx; *reinterpret_cast<float*>(a + 0xe4) = p.vy; *reinterpret_cast<float*>(a + 0xe8) = p.vz;
        *reinterpret_cast<float*>(a + 0x38) = p.yaw;
        if (p.anim != 0xffff) {
            const auto* def = read<Byte*>(a, 0x170);
            Byte* target = def ? read<Byte*>(def, p.anim) : nullptr;
            if (target && read<Byte*>(a, 0x108) != target) reinterpret_cast<std::uint64_t(__fastcall*)(void*, void*)>(s.base + ChangeAnimRva)(a, target);
        }
    }
    // Хост перестал присылать снаряд (попал/взорвался): убрать отражение; погибшее само (стена) заново не ставить ~1 с.
    for (auto& [id, a] : local) {
        auto m = mirrors.find(id);
        if (m == mirrors.end() || s.ticks - m->second.lastSeen > 15) { removeActor(a); if (m != mirrors.end()) mirrors.erase(m); }
    }
    for (auto it = deadMirrors.begin(); it != deadMirrors.end();) { if (s.ticks > it->second) it = deadMirrors.erase(it); else ++it; }
    for (auto it = mirrors.begin(); it != mirrors.end();) {
        if (!local.count(it->first) && s.ticks - it->second.lastSeen > 15) it = mirrors.erase(it); else ++it;
    }
}

void cullLocalProjectiles() {
    if (!thread() || !s.installed || !s.client || !s.active || !replicaOn()) return;
    buildProjDefs();
    if (projDefCount <= 0) return;
    forEachActor([&](Byte* a, int) {
        if (projTypeOf(a) < 0 || (static_cast<std::uint32_t>(read<int>(a, 0x180)) & 0xff000000u) == ProjTag) return false;
        removeActor(a);
        return false;
    });
}

bool applyEnemyGone(int id) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0) return false;
    Byte* target = nullptr;
    // Any class (stage 3): the host's world lost this map actor. Touchable items (weapons, ankhs, artifacts) are each player's own and never sent.
    forEachActor([&](Byte* a, int) {
        if (read<int>(a, 0x180) != id || read<Byte>(a, 0x40) || isPuppet(a)) return false;
        if ((read<unsigned>(a, 0x16c) & 0x100u) && read<Byte*>(a) != s.base + AiVtable) return false;
        target = a; return true;
    });
    static unsigned logged = 0;
    if (++logged <= 60) note("world_enemy_gone_applied", "\"id\":%d,\"found\":%s,\"hp\":%d,\"ai\":%s,\"vt\":\"%llx\"", id, target ? "true" : "false", target ? static_cast<int>(read<std::int16_t>(target, 0x17a)) : 0,
        target && read<Byte*>(target) == s.base + AiVtable ? "true" : "false", target ? static_cast<unsigned long long>(read<Byte*>(target) - s.base) : 0ull);
    s.enemyHostSeen.erase(static_cast<std::uint32_t>(id)); // gone at the host: not "alive there" for the check in checkEnemies
    if (!target) return false;
    removeActor(target);
    return true;
}
bool applyPickup(int id) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0) return false;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) { if (!sphere(a) || read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; target = a; return true; });
    // Шар взят по запросу ЭТОГО клиента (его игрок коснулся его здесь): здоровье/патроны уже у тела игрока на хосте и придут снимком, здесь — то,
    // что игра показывает взявшему: звук подбора, надпись, вспышка (родной consume 0x1d8360 с актором своего игрока; он же убирает шар) и для шара
    // здоровья вспышка полосы здоровья (HUD +0x30, как в OnTouch). Чужой подбор шар просто убирает.
    const auto asked = s.pickupAsked.find(id);
    const bool mine = asked != s.pickupAsked.end() && s.ticks - asked->second <= 300;
    if (asked != s.pickupAsked.end()) s.pickupAsked.erase(asked);
    static unsigned logged = 0; if (++logged <= 30) note("world_pickup_applied", "\"id\":%d,\"found\":%s,\"mine\":%s", id, target ? "true" : "false", mine ? "true" : "false");
    if (!target) return false;
    if (mine && s.ownActor && read<std::int16_t>(s.ownActor, 0x17a) > 0 && std::equal(ConsumePrefix.begin(), ConsumePrefix.end(), s.base + ConsumeRva)) {
        const bool health = read<const Byte*>(target) == s.base + HealthPickupVtable;
        reinterpret_cast<TouchFn>(s.base + ConsumeRva)(target, s.ownActor);
        if (!read<Byte>(target, 0x40)) removeActor(target);
        auto* hud = s.base + HudObjectRva; auto* vt = read<Byte**>(hud);
        if (health && vt) reinterpret_cast<void(__fastcall*)(void*)>(vt[6])(hud);
        return true;
    }
    removeActor(target);
    return true;
}
// Сложность (GameInstance +0x1d8, геттер vtable +0x158 = 0x1ae6a0): от неё — полоса здоровья на HUD (100 на сложностях 1-2, иначе 200 на анкх),
// сколько даёт шар здоровья и урон. Здоровье игрока ведёт хост: при другой сложности у клиента 200 хоста рисовались двумя полосами.
constexpr std::uint32_t GameInstanceRva = 0xaf33a0, DifficultyOffset = 0x1d8;
constexpr std::array<Byte, 7> DifficultyGetter{0x8b, 0x81, 0xd8, 0x01, 0x00, 0x00, 0xc3};
int difficulty() {
    if (!s.base || !std::equal(DifficultyGetter.begin(), DifficultyGetter.end(), s.base + 0x1ae6a0)) return -1;
    return read<int>(s.base + GameInstanceRva, DifficultyOffset);
}
bool applyDifficulty(int value) {
    if (!thread() || !s.installed || !s.client || value < 0 || value > 7) return false;
    const int before = difficulty();
    if (before < 0 || before == value) return false;
    *reinterpret_cast<int*>(s.base + GameInstanceRva + DifficultyOffset) = value;
    note("world_difficulty_adopted", "\"host\":%d,\"before\":%d", value, before);
    return true;
}
namespace {
// Порождённые типы (defs/defines.txt): враги, шары/карта/сила и вспышки появления шаров (Fx_HealthSpawn/AmmoSpawn/PowerSpawn — их клиент только убирает).
constexpr std::array<std::uint16_t, 25> DynTypes{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 1107, 1109, 40, 41, 51, 52, 144, 145, 63, 64, 67};
constexpr std::uint32_t DynTag = 0x60000000u; // метка отражения в Actor+0x180 (у порождённых актёров там -1)
std::array<ProjDef, DynTypes.size()> dynDefs{};
int dynDefCount = -1;
void buildDynDefs() {
    if (dynDefCount >= 0) return;
    dynDefCount = 0;
    if (!projProfile()) return;
    void* table = read<void*>(s.base, DefTableRva);
    if (!table) { dynDefCount = -1; return; }
    for (const auto type : DynTypes) {
        const int key = type;
        auto* node = reinterpret_cast<Byte*(__fastcall*)(void*, const int*)>(s.base + DefLookupRva)(table, &key);
        if (node) dynDefs[dynDefCount++] = {node + 8, type};
    }
    note("world_dynamic_defs", "\"found\":%d", dynDefCount);
}
int dynTypeOf(const Byte* a) {
    const void* def = read<void*>(a, 0x170);
    for (int i = 0; i < dynDefCount; ++i) if (dynDefs[i].def == def) return dynDefs[i].type;
    return -1;
}
// An enemy spawned during play of ANY type (not only the ones in DynTypes): an AI actor's definition starts with its type number (the
// factory key, like 1007 of the player sprite). Such enemies were not mirrored to clients and the client's own were not removed: different
// scorpions/enemies on each machine (friend's run 2026-11-12).
int aiDynTypeOf(const Byte* a) {
    if (read<Byte*>(a) != s.base + AiVtable) return -1;
    const auto* def = read<Byte*>(a, 0x170);
    const int t = def ? read<int>(def) : -1;
    return t > 0 && t < 10000 ? t : -1;
}
bool aiType(int t) { return t < 40 || t >= 1100; }
bool flashType(int t) { return t == 63 || t == 64 || t == 67; }
std::unordered_map<Byte*, HostId> hostDynIds; std::uint32_t nextDynId = 1;
std::uint32_t hostDynamicId(const Byte* actor) {
    const auto it = hostDynIds.find(const_cast<Byte*>(actor));
    return it != hostDynIds.end() && it->second.node == read<Byte*>(actor, 0x10) ? it->second.id : 0xffffffffu;
}
// Хост: объект порождённого актора с этим номером на проводе, если он ещё тот же актор (перед любым чтением сверить со списками секторов).
Byte* hostDynamicActor(std::uint32_t id) {
    for (const auto& [a, dyn] : hostDynIds) if (dyn.id == id) return a;
    return nullptr;
}
std::unordered_map<std::uint32_t, std::uint64_t> dynSeen;   // клиент: id хоста -> тик, когда хост последний раз его прислал
std::unordered_map<std::uint32_t, std::uint64_t> dynMine;   // клиент: отражения, поставленные здесь (id -> тик постановки)
std::unordered_map<std::uint32_t, std::uint64_t> dynAiSeen; // клиент: id хоста порождённого живого врага -> тик (сверка)
std::unordered_map<std::uint32_t, std::uint64_t> dynHold;   // клиент: отражение пропало здесь (шар подобран) — до этого тика заново не ставить
void forgetDynamicAlive(std::uint32_t wireId) { if ((wireId & 0xff000000u) == DynTag) dynAiSeen.erase(wireId & 0x00ffffffu); }
}
int collectDynamic(Dynamic* out, int max) {
    int n = 0;
    if (!thread() || !s.installed) return 0;
    buildDynDefs();
    if (dynDefCount <= 0) return 0;
    std::unordered_map<Byte*, HostId> seen;
    forEachActor([&](Byte* a, int) {
        if (read<int>(a, 0x180) >= 0 || read<Byte>(a, 0x40)) return false; // актёр карты (у них свои пути) или уже убран
        int type = dynTypeOf(a);
        if (type < 0) type = aiDynTypeOf(a);
        const auto* node = read<Byte*>(a, 0x10);
        if (type < 0 || flashType(type) || !node) return false;
        const float x = read<float>(a, 0x18), y = read<float>(a, 0x1c), z = read<float>(a, 0x20);
        const auto it = hostDynIds.find(a);   // every one keeps its number, also beyond `max` (see collectProjectiles)
        const std::uint32_t id = it != hostDynIds.end() && sameIncarnation(it->second, type, node, x, y, z) ? it->second.id : (nextDynId++ & 0x00ffffffu);
        seen[a] = {id, static_cast<std::uint16_t>(type), node, x, y, z};
        if (n >= max) return false;
        Dynamic& d = out[n++];
        d = Dynamic{};
        d.id = id; d.type = static_cast<std::uint16_t>(type);
        d.x = x; d.y = y; d.z = z;
        d.vx = read<float>(a, 0xe0); d.vy = read<float>(a, 0xe4); d.vz = read<float>(a, 0xe8);
        d.yaw = read<float>(a, 0x38); d.scale = read<float>(a, 0x124); d.sector = static_cast<std::int16_t>(read<int>(a, 0x3c));
        d.hp = read<std::int16_t>(a, 0x17a); d.frame = static_cast<std::uint16_t>(read<int>(a, 0x178));
        if (aiType(type) || read<Byte*>(a) == s.base + AiVtable) { d.aiState = static_cast<std::uint16_t>(read<int>(a, 0x1b8)); const int off = animOffset(a); d.anim = off >= 0 ? static_cast<std::uint16_t>(off) : 0xffff; }
        return false;
    });
    hostDynIds.swap(seen);
    return n;
}
static_assert(DynTag == SphereMirrorTag, "the mirror tag of a host dynamic sphere is its wire id prefix");
int takePickup(int id, Byte* body) {
    if (!thread() || !s.installed || s.client || !s.active || !body || id < 0 || read<std::int16_t>(body, 0x17a) <= 0) return 0;
    Byte* target = nullptr;
    const bool dynamic = (static_cast<std::uint32_t>(id) & 0xff000000u) == SphereMirrorTag;
    Byte* wanted = nullptr;
    if (dynamic) wanted = hostDynamicActor(static_cast<std::uint32_t>(id) & 0x00ffffffu);
    if (dynamic && !wanted) return 0;
    // Only a sphere still in the world (the pointer of a dynamic one is checked against the sector lists before any read of it).
    forEachActor([&](Byte* a, int) {
        if (dynamic ? a != wanted : read<int>(a, 0x180) != id) return false;
        if (!sphere(a) || read<Byte>(a, 0x40)) return false;
        target = a; return true;
    });
    if (!target) { if (++s.takeLogged <= 40) note("world_pickup_take", "\"id\":%d,\"result\":\"gone\"", id); return 0; }
    // The body follows its player's pose with a little delay: the touch happened there, not necessarily here. Anything farther is refused.
    const float dx = read<float>(body, 0x18) - read<float>(target, 0x18), dy = read<float>(body, 0x1c) - read<float>(target, 0x1c), dz = read<float>(body, 0x20) - read<float>(target, 0x20);
    if (!(dx * dx + dy * dy <= 448.0f * 448.0f && std::fabs(dz) <= 320.0f)) {
        if (++s.takeLogged <= 40) note("world_pickup_take", "\"id\":%d,\"result\":\"far\",\"dist\":%.0f,\"dz\":%.0f", id, std::sqrt(dx * dx + dy * dy), dz);
        return 0;
    }
    const bool health = read<const Byte*>(target) == s.base + HealthPickupVtable;
    const int hp = read<std::int16_t>(body, 0x17a);
    {   // Through the hooked entry: P14 gives it to the Player of this body (Player() getter scope) and swaps in the weapon its player holds.
        const int before = s.hudKind; s.hudKind = 2;
        reinterpret_cast<TouchFn>(s.base + (health ? HealthTouchRva : AmmoTouchRva))(target, body);
        s.hudKind = before;
    }
    const bool taken = read<Byte>(target, 0x40) != 0;
    if (++s.takeLogged <= 40) note("world_pickup_take", "\"id\":%d,\"result\":\"%s\",\"health\":%s,\"hp_before\":%d,\"hp_after\":%d", id, taken ? "taken" : "refused",
        health ? "true" : "false", hp, static_cast<int>(read<std::int16_t>(body, 0x17a)));
    return taken ? (dynamic ? 2 : 1) : 0;
}
void debugTouch(Byte* own) {
    // client: PSE_DEBUG_TOUCH_CLIENT + PSE_DEBUG_TOUCH_FILE (in a session); host: PSE_DEBUG_TOUCH_HOST + PSE_DEBUG_TOUCH_HOST_FILE (also alone)
    static bool fired = false; char spec[128]{}, file[MAX_PATH]{};
    if (fired || !thread() || !s.installed || (s.client && !s.active) || !own) return;
    if (!GetEnvironmentVariableA(s.client ? "PSE_DEBUG_TOUCH_CLIENT" : "PSE_DEBUG_TOUCH_HOST", spec, sizeof(spec)) ||
        !GetEnvironmentVariableA(s.client ? "PSE_DEBUG_TOUCH_FILE" : "PSE_DEBUG_TOUCH_HOST_FILE", file, sizeof(file)) ||
        GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    fired = true;
    for (char* p = spec; p && *p;) {
        int kind = -1, id = -1;
        if (sscanf_s(p, "%d,%d", &kind, &id) == 2 && kind >= 0 && kind < TouchKinds) {
            static constexpr std::uint32_t vt[TouchKinds]{HealthPickupVtable, AmmoPickupVtable, KeyVtable, WeaponVtable, CheckpointVtable, MapVtable, 0};
            static constexpr std::uint32_t rva[TouchKinds]{HealthTouchRva, AmmoTouchRva, KeyTouchRva, WeaponTouchRva, CheckpointTouchRva, MapTouchRva, 0};
            Byte* target = nullptr; std::uint32_t entry = kind < TouchTeam ? rva[kind] : 0;
            forEachActor([&](Byte* a, int) {
                if (read<int>(a, 0x180) != id) return false;
                if (kind == TouchTeam) { const int cls = teamClassOf(a); if (cls < 0) return false; entry = TeamClasses[cls].touchRva; } // ankh, doll, transmitter or artifact
                else if (read<Byte*>(a) != s.base + vt[kind]) return false;
                target = a; return true;
            });
            note("world_debug_touch", "\"kind\":%d,\"id\":%d,\"found\":%s", kind, id, target ? "true" : "false");
            if (target && entry) reinterpret_cast<TouchFn>(s.base + entry)(target, own); // the hooked native entry: exactly what the engine's touch scan calls
        }
        p = std::strchr(p, ';'); if (p) ++p;
    }
}
void debugRemove() {
    static bool fired = false; char spec[128]{}, file[MAX_PATH]{};
    if (fired || !thread() || !s.installed || s.client) return;
    if (!GetEnvironmentVariableA("PSE_DEBUG_REMOVE", spec, sizeof(spec)) || !GetEnvironmentVariableA("PSE_DEBUG_REMOVE_FILE", file, sizeof(file)) ||
        GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    fired = true;
    for (char* p = spec; p && *p;) {
        const int id = std::atoi(p);
        Byte* target = nullptr;
        forEachActor([&](Byte* a, int) { if (isPuppet(a) || read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; target = a; return true; });
        note("world_debug_remove", "\"id\":%d,\"found\":%s,\"vt\":\"%llx\",\"flags\":\"%x\"", id, target ? "true" : "false",
            target ? static_cast<unsigned long long>(read<Byte*>(target) - s.base) : 0ull, target ? read<unsigned>(target, 0x16c) : 0u);
        if (target) removeActor(target);
        p = std::strchr(p, ','); if (p) ++p;
    }
}
bool popTouch(Touch& out) {
    if (!s.touchCount) return false;
    out = s.touchQueue[s.touchHead]; s.touchHead = (s.touchHead + 1) % s.touchQueue.size(); --s.touchCount;
    return true;
}
// Хост: то же касание, что игрок клиента сделал у себя, — нативным OnTouch телом этого игрока (через хуки: шары -> P14 этому игроку,
// оружие -> P16, ключ -> общий набор ключей). Что сделал свой игрок, решает его клиент: ключ и оружие отдаются без проверки расстояния
// (тело идёт за позой игрока с задержкой); шар — с прежней проверкой takePickup (его может взять и другой игрок).
int applyTouch(const Touch& t, Byte* body) {
    if (!thread() || !s.installed || s.client || !s.active || !body || t.id < 0 || read<std::int16_t>(body, 0x17a) <= 0) return 0;
    if (t.kind == TouchHealth || t.kind == TouchAmmo) return takePickup(t.id, body);
    if (t.kind == TouchMap) {   // a map of the level or one a vase dropped here (mirrored at the client under its dynamic number)
        const bool dynamic = (static_cast<std::uint32_t>(t.id) & 0xff000000u) == SphereMirrorTag;
        Byte* wanted = dynamic ? hostDynamicActor(static_cast<std::uint32_t>(t.id) & 0x00ffffffu) : nullptr;
        Byte* target = nullptr;
        if (!dynamic || wanted) forEachActor([&](Byte* a, int) {
            if (dynamic ? a != wanted : read<int>(a, 0x180) != t.id) return false;
            if (read<Byte*>(a) != s.base + MapVtable || read<Byte>(a, 0x40)) return false;
            target = a; return true;
        });
        if (target) { const int before = s.hudKind; s.hudKind = 2; reinterpret_cast<TouchFn>(s.base + MapTouchRva)(target, body); s.hudKind = before; }
        if (++s.touchAppliedLogged <= 60) note("world_touch_applied", "\"kind\":%u,\"id\":%d,\"result\":\"%s\"", static_cast<unsigned>(t.kind), t.id, target ? "touched" : "gone");
        if (!target) s.mapRevealPending = true; // gone here already (taken by someone else): the asker has it anyway, everyone gets the map
        return target ? 1 : 0;
    }
    if (t.kind == TouchTeam) {   // an ankh / team doll / transmitter the client's player took (or, an ankh, wants) in its own game
        const unsigned kind = t.extra & 0xffu, bit = static_cast<unsigned>(t.extra >> 8);
        const int cls = teamClassOfKind(kind);
        if (cls < 0 || bit >= static_cast<unsigned>(TeamClasses[cls].bits)) return 0;
        Byte* target = nullptr;
        forEachActor([&](Byte* a, int) {
            if (read<int>(a, 0x180) != t.id || read<Byte>(a, 0x40) || teamClassOf(a) != cls) return false;
            target = a; return true;
        });
        const char* result = "gone";
        if (target && kind == static_cast<unsigned>(TeamAnkh)) {
            // Through P14's hooked OnTouch (the caller allows this remote touch): the whole team gets the ankh (health too), consume -> hookConsume
            // queues it -> host.cpp tells every client (EvTeamItem).
            const int before = s.hudKind; s.hudKind = 2;
            reinterpret_cast<TouchFn>(s.base + TeamClasses[cls].touchRva)(target, body);
            s.hudKind = before;
            result = read<Byte>(target, 0x40) ? "taken" : "refused";
        } else if (target) {
            // A doll / transmitter already taken in the client's game: its body gets the bit, the item leaves the host's world without its OnTouch
            // (that would open the host's inventory screen), everyone else gets it (host.cpp: popTeamItem).
            if (auto* owner = read<Byte*>(body, 0x1b8)) teamGrant(owner, static_cast<std::uint8_t>(kind), static_cast<std::uint8_t>(bit));
            const auto* def = read<const Byte*>(target, 0x170);
            removeActor(target);
            queueTeam({t.id, static_cast<std::uint8_t>(kind), static_cast<std::uint8_t>(bit), def, false});
            result = "taken";
        } else if (teamOwned(s.base + LocalPlayerRva, static_cast<std::uint8_t>(kind), static_cast<std::uint8_t>(bit))) {
            // Not in the host's world (taken already, or hidden when the level loaded because the host's player had it): the team has it; the
            // same event again gives it to the asker and removes its copy.
            queueTeam({t.id, static_cast<std::uint8_t>(kind), static_cast<std::uint8_t>(bit), nullptr, false});
            result = "owned";
        }
        if (++s.touchAppliedLogged <= 60) note("world_touch_applied", "\"kind\":%u,\"id\":%d,\"team_kind\":%u,\"bit\":%u,\"result\":\"%s\"", static_cast<unsigned>(t.kind), t.id, kind, bit, result);
        return std::strcmp(result, "gone") == 0 || std::strcmp(result, "refused") == 0 ? 0 : 1;
    }
    if (t.kind != TouchKey && t.kind != TouchWeapon) return 0;
    const bool key = t.kind == TouchKey;
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + (key ? KeyVtable : WeaponVtable) || read<int>(a, 0x180) != t.id || !(read<unsigned>(a, 0x16c) & 0x100u)) return false;
        target = a; return true;
    });
    const char* result = "gone";
    if (target) {
        const int before = s.hudKind; s.hudKind = 2;
        reinterpret_cast<TouchFn>(s.base + (key ? KeyTouchRva : WeaponTouchRva))(target, body);
        s.hudKind = before; result = "touched";
    }
    if (++s.touchAppliedLogged <= 60) note("world_touch_applied", "\"kind\":%u,\"id\":%d,\"result\":\"%s\"", static_cast<unsigned>(t.kind), t.id, result);
    return std::strcmp(result, "touched") == 0 ? 1 : 0;
}
bool clampHealth(Byte* actor, Byte* player, int floor) {
    if (!thread() || !s.installed || !actor || !player) return false;
    const int hp = read<std::int16_t>(actor, 0x17a), cap = (std::max)(healthCap(player), floor);
    if (hp <= cap || cap <= 0) return false;
    *reinterpret_cast<std::int16_t*>(actor + 0x17a) = static_cast<std::int16_t>(cap);
    if (++s.capLogged <= 40) note("world_health_capped", "\"before\":%d,\"cap\":%d,\"difficulty\":%d,\"ankhs\":%d", hp, cap, difficulty(), static_cast<int>(read<std::int16_t>(player, 0x84)));
    return true;
}
bool popSelfDamage(int& amount, int& kind) {
    if (!s.selfCount) return false;
    const auto h = s.selfQueue[s.selfHead]; s.selfHead = (s.selfHead + 1) % s.selfQueue.size(); --s.selfCount;
    amount = h.amount; kind = h.kind; return true;
}
bool applySelfDamage(Byte* body, int amount, int kind) {
    if (!thread() || !s.installed || s.client || !body || amount <= 0 || read<std::int16_t>(body, 0x17a) <= 0) return false;
    const int before = read<std::int16_t>(body, 0x17a);
    s.selfDamage = true;
    reinterpret_cast<DamageFn>(s.base + DamageRva)(body, nullptr, kind & 0xff, static_cast<short>(std::min(amount, 4000)));
    s.selfDamage = false;
    static unsigned logged = 0; if (++logged <= 30) note("world_self_damage_applied", "\"amount\":%d,\"kind\":%d,\"hp_before\":%d,\"hp_after\":%d", amount, kind, before, static_cast<int>(read<std::int16_t>(body, 0x17a)));
    return true;
}
// Тест (клиент): PSE_DEBUG_SELF_DAMAGE_FILE — когда файл появится, свой игрок получает урон без источника (как утопление), один раз.
void debugSelfDamage(Byte* own) {
    static bool done = false; char file[400]{};
    if (done || !thread() || !s.installed || !s.client || !own || !GetEnvironmentVariableA("PSE_DEBUG_SELF_DAMAGE_FILE", file, sizeof(file)) ||
        GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    done = true;
    reinterpret_cast<DamageFn>(s.base + DamageRva)(own, nullptr, 0, 30);
    note("world_debug_self_damage", "\"amount\":30,\"queued\":%zu", s.selfCount);
}
int popCheckpoint() {
    if (!s.cpCount) return -1;
    const int id = s.cpQueue[s.cpHead]; s.cpHead = (s.cpHead + 1) % s.cpQueue.size(); --s.cpCount;
    return id;
}
bool checkpointPlace(int id, float& x, float& y, float& z, float& yaw, int& sector) {
    if (!thread() || !s.installed || id < 0) return false;
    Byte* found = nullptr;
    forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + CheckpointVtable || read<int>(a, 0x180) != id) return false; found = a; return true; });
    if (!found) return false;
    x = read<float>(found, 0x18); y = read<float>(found, 0x1c); z = read<float>(found, 0x20); yaw = read<float>(found, 0x38); sector = read<int>(found, 0x3c);
    return std::isfinite(x + y + z + yaw) && sector >= 0;
}
bool popHit(int& id, int& amount, int& kind) {
    if (!s.hitCount) return false;
    const auto h = s.hitQueue[s.hitHead]; s.hitHead = (s.hitHead + 1) % s.hitQueue.size(); --s.hitCount;
    id = h.id; amount = h.amount; kind = h.kind; ++s.hitsSent;
    return true;
}
bool applyHit(int id, int amount, int kind, Byte* body, unsigned slot) {
    if (!thread() || !s.installed || s.client || !s.active || id < 0 || amount <= 0) return false;
    const bool dynamic = (static_cast<std::uint32_t>(id) & 0xff000000u) == SphereMirrorTag;
    Byte* wanted = nullptr;
    if (dynamic) { wanted = hostDynamicActor(static_cast<std::uint32_t>(id) & 0x00ffffffu); if (!wanted) return false; }
    Byte* target = nullptr;
    forEachActor([&](Byte* a, int) {
        if (dynamic ? a != wanted : read<int>(a, 0x180) != id) return false;
        if (read<Byte*>(a) != s.base + AiVtable || read<Byte>(a, 0x40)) return false;
        target = a; return true;
    });
    const int hp = target ? read<std::int16_t>(target, 0x17a) : 0;
    bool done = false;
    if (target && hp > 0 && (read<unsigned>(target, 0x16c) & 0x20u)) {
        // The same native Damage the client's own shot would have made, from that player's body (the enemy turns to it, a kill is its kill).
        s.clientHit = true; s.hitOrigin = slot;
        reinterpret_cast<DamageFn>(s.base + DamageRva)(target, body && read<std::int16_t>(body, 0x17a) > 0 ? body : nullptr, kind & 0xff, static_cast<short>(std::min(amount, 4000)));
        s.clientHit = false; s.hitOrigin = 0; done = true;
    }
    if (++s.hitAppliedLogged <= 40) note("world_hit_applied", "\"id\":%d,\"amount\":%d,\"kind\":%d,\"found\":%s,\"hp_before\":%d,\"hp_after\":%d", id, amount, kind,
        target ? "true" : "false", hp, target ? static_cast<int>(read<std::int16_t>(target, 0x17a)) : 0);
    return done;
}
// Test (host, inside the world tick): PSE_DEBUG_ITEM=<defines.txt type> + PSE_DEBUG_ITEM_FILE: when the file appears, that item is spawned
// 200 units in front of the host's player (as a vase drops it: a dynamic actor, mirrored to the clients); PSE_DEBUG_ITEM_TAKE_FILE: when that
// file appears, the host's player stands on it (and takes it).
void debugItem(Byte* own) {
    static Byte* spawned = nullptr; static bool fired = false, taken = false;
    char v[16]{}, file[MAX_PATH]{};
    if (!thread() || !s.installed || s.client || !s.active || !own || !GetEnvironmentVariableA("PSE_DEBUG_ITEM", v, sizeof(v))) return;
    if (!fired && GetEnvironmentVariableA("PSE_DEBUG_ITEM_FILE", file, sizeof(file)) && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES && projProfile()) {
        fired = true;
        const float yaw = read<float>(own, 0x38), x = read<float>(own, 0x18) + 200.0f * std::sin(yaw), y = read<float>(own, 0x1c) + 200.0f * std::cos(yaw);
        const int sector = read<int>(own, 0x3c);
        const float floor = floorAt(x, y, read<float>(own, 0x20), sector);
        const float pos[3]{x, y, std::isfinite(floor) ? floor : read<float>(own, 0x20)};
        spawned = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, std::atoi(v), pos, 0.0f, sector));
        note("world_debug_item", "\"type\":%d,\"spawned\":%s,\"pos\":[%.0f,%.0f,%.0f],\"sector\":%d", std::atoi(v), spawned ? "true" : "false", pos[0], pos[1], pos[2], sector);
    }
    if (fired && !taken && spawned && GetEnvironmentVariableA("PSE_DEBUG_ITEM_TAKE_FILE", file, sizeof(file)) && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        taken = true; bool alive = false;
        forEachActor([&](Byte* a, int) { if (a != spawned) return false; alive = !read<Byte>(a, 0x40); return true; });
        const bool ok = alive && teleport(own, read<float>(spawned, 0x18), read<float>(spawned, 0x1c), read<float>(spawned, 0x20) + 48.0f, read<int>(spawned, 0x3c)); // falls onto it: touches are tested while moving
        note("world_debug_item_take", "\"alive\":%s,\"ok\":%s", alive ? "true" : "false", ok ? "true" : "false");
    }
}

// Test (host, inside the world tick): PSE_DEBUG_WOUND=<map actor number> - PSE_DEBUG_WOUND_FILE: the host's player hits it for 1 (a wound:
// the hit flash for everyone), PSE_DEBUG_WOUND_FILE2: for 30000 (broken, remembered for clients that join later).
// PSE_DEBUG_GOTO="x,y,z" + PSE_DEBUG_GOTO_FILE: the host's player is put there (e.g. into the level exit).
void debugBreakGoto(Byte* own) {
    static int step = 0; static bool went = false;
    char v[48]{}, file[MAX_PATH]{};
    if (!thread() || !s.installed || s.client || !own) return;   // the goto also with the host alone (a stock exit box for comparison)
    if (step < 2 && s.active && GetEnvironmentVariableA("PSE_DEBUG_WOUND", v, sizeof(v)) &&
        GetEnvironmentVariableA(step == 0 ? "PSE_DEBUG_WOUND_FILE" : "PSE_DEBUG_WOUND_FILE2", file, sizeof(file)) && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        const int id = std::atoi(v); const short amount = step == 0 ? 1 : 30000; ++step;
        Byte* target = nullptr;
        forEachActor([&](Byte* a, int) { if (read<int>(a, 0x180) != id || read<Byte>(a, 0x40) || isPuppet(a)) return false; target = a; return true; });
        const int before = target ? read<std::int16_t>(target, 0x17a) : 0;
        if (target) reinterpret_cast<DamageFn>(s.base + DamageRva)(target, own, 0, amount);
        note("world_debug_wound", "\"id\":%d,\"amount\":%d,\"found\":%s,\"hp_before\":%d,\"hp_after\":%d", id, amount, target ? "true" : "false", before, target ? static_cast<int>(read<std::int16_t>(target, 0x17a)) : 0);
    }
    float x = 0, y = 0, z = 0;
    if (!went && GetEnvironmentVariableA("PSE_DEBUG_GOTO", v, sizeof(v)) && sscanf_s(v, "%f,%f,%f", &x, &y, &z) == 3 &&
        GetEnvironmentVariableA("PSE_DEBUG_GOTO_FILE", file, sizeof(file)) && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
        went = true;
        const int sector = findSector(x, y, z);
        const bool ok = sector >= 0 && teleport(own, x, y, z + 16.0f, sector);
        note("world_debug_goto", "\"ok\":%s,\"sector\":%d", ok ? "true" : "false", sector);
    }
}
void applyDynamic(const Dynamic* in, int count) {
    if (!thread() || !s.installed || !s.client || !s.active) return;
    buildDynDefs();
    if (dynDefCount <= 0) return;
    std::unordered_map<std::uint32_t, Byte*> local;
    forEachActor([&](Byte* a, int) {
        const auto tag = static_cast<std::uint32_t>(read<int>(a, 0x180));
        if ((tag & 0xff000000u) == DynTag && !read<Byte>(a, 0x40)) local[tag & 0x00ffffffu] = a;
        return false;
    });
    for (int i = 0; i < count; ++i) {
        const Dynamic& d = in[i];
        if (!std::isfinite(d.x + d.y + d.z + d.vx + d.vy + d.vz + d.yaw + d.scale) || d.sector < 0) continue;
        if (d.hp > 0 && deadByEvent(DynTag | (d.id & 0x00ffffffu))) continue; // sent before its death arrived here: neither revived nor set up again
        dynSeen[d.id] = s.ticks;
        auto it = local.find(d.id);
        Byte* a = it != local.end() ? it->second : nullptr;
        if (!a) {
            if (dynMine.erase(d.id)) dynHold[d.id] = s.ticks + 90; // было отражение и пропало здесь (шар взят): хост ещё не узнал, подождать
            if (auto h = dynHold.find(d.id); h != dynHold.end()) { if (s.ticks < h->second) continue; dynHold.erase(h); }
            const float pos[3]{d.x, d.y, d.z};
            a = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, d.type, pos, d.yaw, d.sector));
            if (!a) continue;
            *reinterpret_cast<int*>(a + 0x180) = static_cast<int>(DynTag | (d.id & 0x00ffffffu));
            dynMine[d.id] = s.ticks; local[d.id] = a;
            static unsigned logged = 0; if (++logged <= 40) note("world_dynamic_spawned", "\"id\":%u,\"type\":%u,\"pos\":[%.0f,%.0f,%.0f]", d.id, d.type, d.x, d.y, d.z);
        }
        if (d.scale > 0 && d.scale < 16) *reinterpret_cast<float*>(a + 0x124) = d.scale; // шар двойного размера (A_RandomItem: Scale 2) — и больше даёт
        if (aiType(d.type) || read<Byte*>(a) == s.base + AiVtable) {
            if (d.hp > 0) dynAiSeen[d.id] = s.ticks;
            Enemy e; e.x = d.x; e.y = d.y; e.z = d.z; e.vx = d.vx; e.vy = d.vy; e.vz = d.vz; e.yaw = d.yaw; e.hp = d.hp; e.sector = d.sector; e.aiState = d.aiState; e.anim = d.anim; e.frame = d.frame;
            steerEnemy(a, e);
        } else {
            const float dx = d.x - read<float>(a, 0x18), dy = d.y - read<float>(a, 0x1c), dz = d.z - read<float>(a, 0x20);
            if (dx * dx + dy * dy + dz * dz > 4.0f) {
                if (read<int>(a, 0x3c) != d.sector) teleport(a, d.x, d.y, d.z, d.sector);
                else { *reinterpret_cast<float*>(a + 0x18) = d.x; *reinterpret_cast<float*>(a + 0x1c) = d.y; *reinterpret_cast<float*>(a + 0x20) = d.z; }
            }
        }
    }
    // Хост перестал присылать (враг убран, шар подобран кем-то): убрать отражение. 30 тиков = 10 снимков врагов подряд.
    for (auto& [id, a] : local) {
        auto seenIt = dynSeen.find(id);
        if (seenIt == dynSeen.end() || s.ticks - seenIt->second > 30) { removeActor(a); dynMine.erase(id); if (seenIt != dynSeen.end()) dynSeen.erase(seenIt); }
    }
    for (auto it = dynSeen.begin(); it != dynSeen.end();) { if (s.ticks - it->second > 300) it = dynSeen.erase(it); else ++it; }
    for (auto it = dynHold.begin(); it != dynHold.end();) { if (s.ticks > it->second + 300) it = dynHold.erase(it); else ++it; }
}
// Client, every 2 s: are the enemies here the host's? Logs what differs (world_enemy_mismatch), so a play session shows the cause of any
// "his mobs are not mine" report: local_only = alive here, not alive at the host (missed death/removal); host_only = alive at the host, not
// here (removed here wrongly, never appeared); local_dynamic = an enemy spawned by this machine itself (should never live); host_dynamic_missing
// = an enemy the host spawned during play that has no mirror here.
// Test: PSE_DEBUG_SPAWN_AI[_CLIENT]="count" + PSE_DEBUG_SPAWN_AI_FILE — when the file appears, spawn `count` enemies of the type of the first
// map enemy in front of `anchor` (as a vase or a dying enemy spawns one during play). Host: they must be mirrored at the client; client: its
// own must be removed (the host decides the enemies).
void debugSpawnAi(Byte* anchor) {
    static bool fired = false; char v[16]{}, file[MAX_PATH]{};
    if (fired || !thread() || !s.installed || !s.active || !anchor) return;
    if (!GetEnvironmentVariableA(s.client ? "PSE_DEBUG_SPAWN_AI_CLIENT" : "PSE_DEBUG_SPAWN_AI", v, sizeof(v)) || !GetEnvironmentVariableA("PSE_DEBUG_SPAWN_AI_FILE", file, sizeof(file)) ||
        GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    fired = true;
    // Prefer an enemy type the fixed DynTypes list does not know (the generic path); otherwise the first map enemy's type.
    int type = -1, known = -1; std::string types;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) < 0) return false;
        const auto* d = read<Byte*>(a, 0x170); const int t = d ? read<int>(d) : -1;
        if (t <= 0) return false;
        if (types.size() < 120 && types.find(std::to_string(t) + ",") == std::string::npos) types += std::to_string(t) + ",";
        if (std::find(DynTypes.begin(), DynTypes.end(), static_cast<std::uint16_t>(t)) == DynTypes.end()) { if (type < 0) type = t; }
        else if (known < 0) known = t;
        return false;
    });
    if (type < 0) type = known;
    note("world_debug_ai_types", "\"map_enemy_types\":\"%s\"", types.c_str());
    const int count = std::clamp(std::atoi(v), 1, 8);
    const float yaw = read<float>(anchor, 0x38), fx = std::sin(yaw), fy = std::cos(yaw);
    int made = 0; std::string numbers; // +0x180 of each spawned enemy: -1, also when the engine handed out the object of a removed map enemy
    for (int i = 0; i < count && type > 0; ++i) {
        const float side = (i - (count - 1) * 0.5f) * 90.0f;
        const float pos[3]{read<float>(anchor, 0x18) + fx * 260 + fy * side, read<float>(anchor, 0x1c) + fy * 260 - fx * side, read<float>(anchor, 0x20)};
        const int sector = findSector(pos[0], pos[1], pos[2]);
        if (sector < 0) continue;
        if (auto* made_actor = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, type, pos, yaw + 3.14159265f, sector))) {
            numbers += (made++ ? "," : "") + std::to_string(read<int>(made_actor, 0x180));
        }
    }
    note("world_debug_spawn_ai", "\"type\":%d,\"asked\":%d,\"spawned\":%d,\"in_dyn_types\":%s,\"numbers\":[%s]", type, count, made, std::find(DynTypes.begin(), DynTypes.end(), static_cast<std::uint16_t>(type)) != DynTypes.end() ? "true" : "false", numbers.c_str());
}
void checkEnemies() {
    if (!thread() || !s.installed || !s.client || !s.active || !replicaOn()) return;
    static unsigned lines = 0;
    if (lines >= 300) return;
    struct Item { std::int64_t id; int type; float x, y, z; };
    std::vector<Item> localOnly, hostOnly, localDyn, dynMissing;
    std::unordered_map<std::uint32_t, bool> localMap, localMirror;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + AiVtable || read<Byte>(a, 0x40)) return false;
        const int id = read<int>(a, 0x180);
        const auto tag = static_cast<std::uint32_t>(id);
        const auto* def = read<Byte*>(a, 0x170);
        const Item it{id, def ? read<int>(def) : -1, read<float>(a, 0x18), read<float>(a, 0x1c), read<float>(a, 0x20)};
        if ((tag & 0xff000000u) == DynTag) { localMirror[tag & 0x00ffffffu] = true; return false; }
        if (id < 0) { localDyn.push_back(it); return false; }
        if (read<std::int16_t>(a, 0x17a) <= 0) return false;
        localMap[tag] = true;
        const auto seen = s.enemyHostSeen.find(tag);
        if (seen == s.enemyHostSeen.end() || s.ticks - seen->second > 600) localOnly.push_back(it);
        return false;
    });
    for (const auto& [id, t] : s.enemyHostSeen) if (s.ticks - t <= 120 && !localMap.count(id)) hostOnly.push_back({id, -1, 0, 0, 0});
    std::string hostOnlyLocal; // what this machine has under the number of a host-only enemy (a dead copy, another class, nothing)
    for (std::size_t i = 0; i < hostOnly.size() && i < 4; ++i) {
        Byte* found = nullptr;
        forEachActor([&](Byte* a, int) { if (read<int>(a, 0x180) != hostOnly[i].id) return false; found = a; return true; });
        char b[160];
        if (found) sprintf_s(b, "%s[%lld,\"%llx\",%d,%u,\"%x\"]", i ? "," : "", hostOnly[i].id, static_cast<unsigned long long>(read<Byte*>(found) - s.base),
            static_cast<int>(read<std::int16_t>(found, 0x17a)), static_cast<unsigned>(read<Byte>(found, 0x40)), read<unsigned>(found, 0x16c));
        else sprintf_s(b, "%s[%lld,\"none\"]", i ? "," : "", hostOnly[i].id);
        hostOnlyLocal += b;
    }
    for (const auto& [id, t] : dynAiSeen) if (s.ticks - t <= 60 && !localMirror.count(id)) dynMissing.push_back({id, -1, 0, 0, 0});
    if (localOnly.empty() && hostOnly.empty() && localDyn.empty() && dynMissing.empty()) return;
    auto list = [](const std::vector<Item>& v) {
        std::string out; char b[96];
        for (std::size_t i = 0; i < v.size() && i < 6; ++i) { sprintf_s(b, "%s[%lld,%d,%.0f,%.0f,%.0f]", i ? "," : "", v[i].id, v[i].type, v[i].x, v[i].y, v[i].z); out += b; }
        return out;
    };
    ++lines;
    note("world_enemy_mismatch", "\"local_only\":%zu,\"host_only\":%zu,\"local_dynamic\":%zu,\"host_dynamic_missing\":%zu,\"local_only_list\":[%s],\"host_only_list\":[%s],\"local_dynamic_list\":[%s],\"missing_list\":[%s],\"host_only_here\":[%s]",
        localOnly.size(), hostOnly.size(), localDyn.size(), dynMissing.size(), list(localOnly).c_str(), list(hostOnly).c_str(), list(localDyn).c_str(), list(dynMissing).c_str(), hostOnlyLocal.c_str());
}
void cullLocalDynamic() {
    if (!thread() || !s.installed || !s.client || !s.active || !replicaOn()) return;
    buildDynDefs();
    if (dynDefCount <= 0) return;
    unsigned culled = 0;
    forEachActor([&](Byte* a, int) {
        if (read<int>(a, 0x180) >= 0 || read<Byte>(a, 0x40) || (dynTypeOf(a) < 0 && aiDynTypeOf(a) < 0)) return false; // карта, отражение (метка > 0), уже убран, не наш тип
        removeActor(a); ++culled;
        return false;
    });
    static unsigned logged = 0; if (culled && ++logged <= 30) note("world_dynamic_culled", "\"count\":%u", culled);
}
bool popSwitch(int& face, int& event) {
    while (s.switchOpCount) {
        const auto v = s.switchOpQueue[s.switchOpHead];
        s.switchOpHead = (s.switchOpHead + 1) % s.switchOpQueue.size();
        --s.switchOpCount;
        if (v.reset) continue;
        face = v.face; event = v.evOrTag;
        return true;
    }
    return false;
}
int switchEventTag(int evIdx) {
    if (!thread() || !s.installed) return -1;
    return eventTag(evIdx);
}
bool applySwitch(int faceIdx, int evIdx) {
    if (!thread() || !s.installed || !s.client || !s.active || !s.remoteTrigger || faceIdx < 0 || evIdx < 0) return false;
    auto* faces = read<Byte*>(s.base, FacesRva); auto* evs = read<Byte*>(s.base, EventsRva);
    if (!faces || !evs || static_cast<std::uint64_t>(faceIdx) >= read<std::uint64_t>(s.base, FaceCountRva) ||
        static_cast<std::uint64_t>(evIdx) >= read<std::uint64_t>(s.base, EventCountRva)) return false;
    auto* face = faces + static_cast<std::size_t>(faceIdx) * FaceStride; auto* ev = evs + static_cast<std::size_t>(evIdx) * 8;
    const int type = read<std::int16_t>(ev);
    if (read<std::int16_t>(face, 0x20) != evIdx || type < 200 || type > 203) { note("world_switch_refused", "\"face\":%d,\"ev\":%d,\"type\":%d", faceIdx, evIdx, type); return false; }
    static const float zero[3]{};
    ForeignScope foreign; s.switchReplay = true;
    const bool changed = reinterpret_cast<UseSwitchFn>(s.base + UseSwitchRva)(face, ev, zero) != 0;
    s.switchReplay = false;
    if (changed) {
        // hookRemoteTrigger suppressed SendRemoteTrigger during switch replay; immediately apply its idempotent
        // non-SpawnMover side effects (type 48 DropPad lift, type 23 FloorPlate reset on tag+1).
        const int tag = read<std::int16_t>(ev, 4);
        const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
        for (std::uint64_t i = 0; i < nEv && nEv < 20000; ++i) {
            const Byte* other = evs + i * 8;
            const int oType = read<std::int16_t>(other);
            const int oSec = read<std::int16_t>(other, 2);
            const int oTag = read<std::int16_t>(other, 4);
            if (oType == 48 && oTag == tag) {
                if (auto* pad = sectorThinker(oSec, DropPadVtable); pad && read<int>(pad, 0xf0) == 2)
                    padMove(pad, 3, 6);
            } else if (oType == 23 && oTag + 1 == tag) {
                if (auto* fm = sectorThinker(oSec, FloorMoverVtable)) {
                    const int st = read<int>(fm, 0xdc);
                    if ((st == 1 || st == 3) && toggleFloorProfileOk()) {
                        reinterpret_cast<void(__fastcall*)(void*)>(s.base + ToggleFloorRva)(fm);
                        s.floorGrace[oSec] = s.ticks;
                    }
                }
            } else if (oType == 25 && oTag == tag) {
                if (auto* fm = sectorThinker(oSec, FloorMoverVtable); fm && toggleFloorProfileOk()) {
                    reinterpret_cast<void(__fastcall*)(void*)>(s.base + ToggleFloorRva)(fm);
                    s.floorGrace[oSec] = s.ticks;
                }
            }
        }
    }
    note("world_switch_applied", "\"face\":%d,\"ev\":%d,\"changed\":%s", faceIdx, evIdx, changed ? "true" : "false");
    return changed;
}
bool applySwitchHost(int faceIdx, int evIdx) {
    if (!thread() || !s.installed || s.client || !s.active || !s.useSwitch || faceIdx < 0 || evIdx < 0) return false;
    auto* faces = read<Byte*>(s.base, FacesRva); auto* evs = read<Byte*>(s.base, EventsRva);
    if (!faces || !evs || static_cast<std::uint64_t>(faceIdx) >= read<std::uint64_t>(s.base, FaceCountRva) ||
        static_cast<std::uint64_t>(evIdx) >= read<std::uint64_t>(s.base, EventCountRva)) return false;
    auto* face = faces + static_cast<std::size_t>(faceIdx) * FaceStride; auto* ev = evs + static_cast<std::size_t>(evIdx) * 8;
    const int type = read<std::int16_t>(ev);
    if (read<std::int16_t>(face, 0x20) != evIdx || type < 200 || type > 203) { note("world_switch_host_refused", "\"face\":%d,\"ev\":%d,\"type\":%d", faceIdx, evIdx, type); return false; }
    static const float zero[3]{};
    // Call through hookUseSwitch WITHOUT switchReplay so SendRemoteTrigger executes AND EvSwitch is broadcast if it changed.
    // UseWallSwitch is idempotent (only flips OFF->ON): if P2's native BUTTON_USE already flipped it, this returns false cleanly.
    ForeignScope foreign;
    const bool changed = reinterpret_cast<UseSwitchFn>(s.base + UseSwitchRva)(face, ev, zero) != 0;
    note("world_switch_host_applied", "\"face\":%d,\"ev\":%d,\"tag\":%d,\"changed\":%s", faceIdx, evIdx, eventTag(evIdx), changed ? "true" : "false");
    return changed;
}
bool popSwitchOp(SwitchOp& out) {
    if (!s.switchOpCount) return false;
    out = s.switchOpQueue[s.switchOpHead];
    s.switchOpHead = (s.switchOpHead + 1) % s.switchOpQueue.size();
    --s.switchOpCount;
    return true;
}
bool applySwitchReset(int tag) {
    if (!thread() || !s.installed || !s.client || !s.active || !s.resetSwitch || tag < 0) return false;
    ForeignScope foreign; s.resetReplay = true;
    reinterpret_cast<void(__fastcall*)(int)>(s.resetSwitch)(tag);
    s.resetReplay = false;
    s.laserGrace.erase(tag);
    if (tag > 0) s.laserGrace.erase(tag - 1);
    auto* evs = read<Byte*>(s.base, EventsRva);
    const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
    for (std::uint64_t i = 0; evs && i < nEv && nEv < 20000; ++i) {
        const Byte* ev = evs + i * 8;
        if (read<std::int16_t>(ev) == 23 && read<std::int16_t>(ev, 4) == tag) {
            const int oSec = read<std::int16_t>(ev, 2);
            if (sectorThinker(oSec, FloorMoverVtable)) s.floorGrace[oSec] = s.ticks;
        }
    }
    note("world_switch_reset_applied", "\"tag\":%d", tag);
    return true;
}
namespace {
void scanPlatforms() {
    if (s.platformsScanned) return;
    s.platformsScanned = true; s.floatSectors.clear(); s.padSectors.clear(); s.floorEvents.clear(); s.lasers.clear();
    const auto n = sectorCount();
    for (std::uint64_t i = 0; i < n && n <= 8192; ++i) {
        if (sectorThinker(static_cast<int>(i), FloatingVtable)) s.floatSectors.push_back(static_cast<int>(i));
        if (sectorThinker(static_cast<int>(i), DropPadVtable)) s.padSectors.push_back(static_cast<int>(i));
    }
    auto* evs = read<Byte*>(s.base, EventsRva);
    const auto nEv = read<std::uint64_t>(s.base, EventCountRva);
    for (std::uint64_t i = 0; evs && i < nEv && nEv < 20000; ++i) {
        const Byte* ev = evs + i * 8;
        const int type = read<std::int16_t>(ev);
        const int sec = read<std::int16_t>(ev, 2);
        if ((type != 23 && type != 25) || sec < 0 || static_cast<std::uint64_t>(sec) >= n || sec > 32767) continue;
        if (std::none_of(s.floorEvents.begin(), s.floorEvents.end(), [&](const State::FloorEvent& f) { return f.sector == sec; })) {
            s.floorEvents.push_back({sec, type});
            if (s.client) {
                const auto pr = probe(sec);
                if (pr.valid && std::isfinite(pr.floorD)) s.floorOrigZ.emplace(sec, -pr.floorD);
            }
        }
    }
    auto* actors = read<Byte*>(s.base, MapActorsRva);
    const auto actorCount = read<std::uint64_t>(s.base, MapActorCountRva);
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + LaserVtable || read<Byte>(a, 0x40)) return false;
        const int id = read<int>(a, 0x180);
        if (id < 0 || id > 32767) return false;
        int tag = -1;
        if (actors && static_cast<std::uint64_t>(id) < actorCount && actorCount < 100000)
            tag = read<std::int16_t>(actors + static_cast<std::size_t>(id) * MapActorStride + 10);
        s.lasers.push_back({id, tag, read<Byte>(a, 0x1b8) != 0});
        return false;
    });
    note("world_platforms", "\"floating\":%zu,\"drop_pads\":%zu,\"floors\":%zu,\"lasers\":%zu", s.floatSectors.size(), s.padSectors.size(), s.floorEvents.size(), s.lasers.size());
}
void pollLasers() {
    if (s.client || !s.installed) return;
    scanPlatforms();
    if (s.lasers.empty()) return;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + LaserVtable || read<Byte>(a, 0x40)) return false;
        const int id = read<int>(a, 0x180);
        for (auto& t : s.lasers) {
            if (t.id != id) continue;
            const bool active = read<Byte>(a, 0x1b8) != 0;
            if (active != t.active) {
                t.active = active;
                const float timer = active ? 0.0f : read<float>(a, 0x1bc);
                if (s.laserCount < s.laserQueue.size())
                    s.laserQueue[(s.laserHead + s.laserCount++) % s.laserQueue.size()] = {static_cast<std::int16_t>(id), active, timer};
                note("world_laser_changed", "\"id\":%d,\"tag\":%d,\"active\":%s,\"timer\":%.1f", id, t.tag, active ? "true" : "false", timer);
            }
            break;
        }
        return false;
    });
}
}
bool popLaser(Laser& out) {
    if (!s.laserCount) return false;
    out = s.laserQueue[s.laserHead];
    s.laserHead = (s.laserHead + 1) % s.laserQueue.size();
    --s.laserCount;
    return true;
}
int collectLasers(Laser* out, int max) {
    if (!thread() || !s.installed || s.client || !out || max <= 0) return 0;
    scanPlatforms(); // initialize laser baseline on tick 1 so joinSerial and next tick's pollLasers never miss a transition
    int n = 0;
    forEachActor([&](Byte* a, int) {
        if (n >= max) return true;
        if (read<Byte*>(a) != s.base + LaserVtable || read<Byte>(a, 0x40)) return false;
        const int id = read<int>(a, 0x180);
        if (id < 0 || id > 32767) return false;
        const bool active = read<Byte>(a, 0x1b8) != 0;
        out[n++] = {static_cast<std::int16_t>(id), active, active ? 0.0f : read<float>(a, 0x1bc)};
        return false;
    });
    return n;
}
bool applyLaser(int id, bool active, float timer, bool reliable) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0 || id > 32767) return false;
    static bool profileChecked = false, profileOk = false;
    if (!profileChecked) {
        profileChecked = true;
        profileOk = std::equal(LaserDisablePrefix.begin(), LaserDisablePrefix.end(), s.base + LaserDisableRva) &&
                    std::equal(LaserEnablePrefix.begin(), LaserEnablePrefix.end(), s.base + LaserEnableRva);
        if (!profileOk) note("world_profile_mismatch", "\"site\":\"laser_beam\"");
    }
    if (!profileOk) return false;
    Byte* found = nullptr;
    forEachActor([&](Byte* a, int) {
        if (read<Byte*>(a) != s.base + LaserVtable || read<Byte>(a, 0x40) || read<int>(a, 0x180) != id) return false;
        found = a;
        return true;
    });
    if (!found) return false;
    int tag = -1;
    auto* actors = read<Byte*>(s.base, MapActorsRva);
    const auto actorCount = read<std::uint64_t>(s.base, MapActorCountRva);
    if (actors && static_cast<std::uint64_t>(id) < actorCount && actorCount < 100000)
        tag = read<std::int16_t>(actors + static_cast<std::size_t>(id) * MapActorStride + 10);
    if (tag >= 0) {
        if (!reliable) {
            const auto it = s.laserGrace.find(tag);
            if (it != s.laserGrace.end() && s.ticks - it->second < 60) return false;
        } else {
            s.laserGrace[tag] = s.ticks; // protect reliable EvLaser against an older unreliable WorldSnapshot on channel 1
        }
    }
    const bool localActive = read<Byte>(found, 0x1b8) != 0;
    const bool changed = localActive != active;
    if (changed) {
        using BeamFn = void(__fastcall*)(void*);
        reinterpret_cast<BeamFn>(s.base + (active ? LaserEnableRva : LaserDisableRva))(found);
    }
    if (!active && std::isfinite(timer)) {
        auto* localTimer = reinterpret_cast<float*>(found + 0x1bc);
        const float synced = timer > 1.5f ? timer : 2.0f;
        if (changed || !std::isfinite(*localTimer) || std::fabs(*localTimer - synced) > 15.0f) *localTimer = synced;
    }
    if (changed) note("world_laser_applied", "\"id\":%d,\"tag\":%d,\"active\":%s,\"timer\":%.1f,\"reliable\":%s", id, tag, active ? "true" : "false", timer, reliable ? "true" : "false");
    return changed;
}
void debugSwitch() {
    if (!thread() || !s.installed || (s.client && !s.active) || !s.useSwitch) return;
    static bool armed = true;
    char spec[64]{}, file[MAX_PATH]{};
    const char* envSpec = s.client ? "PSE_DEBUG_SWITCH_CLIENT" : "PSE_DEBUG_SWITCH";
    const char* envFile = s.client ? "PSE_DEBUG_SWITCH_CLIENT_FILE" : "PSE_DEBUG_SWITCH_FILE";
    if (!GetEnvironmentVariableA(envSpec, spec, sizeof(spec)) || !GetEnvironmentVariableA(envFile, file, sizeof(file))) return;
    const bool exists = GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES;
    if (!exists) { armed = true; return; }
    if (!armed) return;
    armed = false;
    int faceIdx = -1, evIdx = -1;
    if (sscanf_s(spec, "%d,%d", &faceIdx, &evIdx) != 2) { faceIdx = -1; evIdx = std::atoi(spec); }
    auto* faces = read<Byte*>(s.base, FacesRva); auto* evs = read<Byte*>(s.base, EventsRva);
    const auto fCount = read<std::uint64_t>(s.base, FaceCountRva), eCount = read<std::uint64_t>(s.base, EventCountRva);
    if (!faces || !evs || evIdx < 0 || static_cast<std::uint64_t>(evIdx) >= eCount || eCount >= 20000) {
        note("world_debug_switch", "\"ok\":false,\"face\":%d,\"ev\":%d", faceIdx, evIdx); return;
    }
    auto* ev = evs + static_cast<std::size_t>(evIdx) * 8;
    static const float zero[3]{};
    bool changed = false;
    if (faceIdx >= 0 && static_cast<std::uint64_t>(faceIdx) < fCount) {
        changed = reinterpret_cast<UseSwitchFn>(s.base + UseSwitchRva)(faces + static_cast<std::size_t>(faceIdx) * FaceStride, ev, zero) != 0;
    } else {
        for (std::uint64_t i = 0; i < fCount && fCount < 200000; ++i) {
            auto* f = faces + i * FaceStride;
            if (read<std::int16_t>(f, 0x20) != evIdx) continue;
            if (faceIdx < 0) faceIdx = static_cast<int>(i);
            if (reinterpret_cast<UseSwitchFn>(s.base + UseSwitchRva)(f, ev, zero) != 0) {
                faceIdx = static_cast<int>(i);
                changed = true;
                break;
            }
        }
    }
    note("world_debug_switch", "\"ok\":%s,\"face\":%d,\"ev\":%d,\"tag\":%d,\"changed\":%s,\"role\":\"%s\"",
        faceIdx >= 0 ? "true" : "false", faceIdx, evIdx, eventTag(evIdx), changed ? "true" : "false", s.client ? "client" : "host");
}
// Сдвиг плоскости сектора (0x1ce510: сектор, потолок?, дельта по высоте) — то, чем тики дверей/лифтов двигают пол (dl=0) и потолок (dl=1):
// вместе с плоскостью двигает вершины граней сектора. Высота плоскости — +0x18 у плоскости пола (+0x68) / потолка (+0x70).
constexpr std::uint32_t MovePlaneRva = 0x1ce510;
constexpr std::array<Byte, 16> MovePlanePrefix{0x48, 0x8b, 0xc4, 0x88, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55, 0x56, 0x57, 0x41, 0x56, 0x48};
std::unordered_map<int, std::uint64_t> sectorBusySince; // клиент: сектор -> последний тик, когда в нём работал свой механизм
std::vector<bool> sectorEverMoved;                      // хост: сектор двигался в этом мире
namespace {
void noteSectorMoved(int sector) {
    if (s.client || sector < 0) return;
    const auto count = sectorCount();
    if (!count || count > 8192 || static_cast<std::uint64_t>(sector) >= count) return;
    if (sectorEverMoved.size() != count) sectorEverMoved.assign(static_cast<std::size_t>(count), false);
    sectorEverMoved[static_cast<std::size_t>(sector)] = true;
}
}
int collectSectors(SectorState* out, int max, bool movingOnly) {
    if (!thread() || !s.installed || s.client) return 0;
    const auto count = sectorCount();
    if (!count || count > 8192) return 0;
    if (sectorEverMoved.size() != count) sectorEverMoved.assign(static_cast<std::size_t>(count), false);
    int n = 0;
    for (std::uint64_t i = 0; i < count && n < max; ++i) {
        auto* sec = sectorAt(static_cast<std::int64_t>(i));
        if (!sec) continue;
        const bool moving = (read<Byte>(sec, 0x14) & 4) != 0;
        if (moving) sectorEverMoved[static_cast<std::size_t>(i)] = true;
        if (movingOnly ? !moving : !sectorEverMoved[static_cast<std::size_t>(i)]) continue;
        const auto p = probe(static_cast<int>(i));
        if (p.valid) out[n++] = {static_cast<std::int16_t>(i), p.floorD, p.ceilingD};
    }
    return n;
}
void applySectors(const SectorState* in, int count) {
    if (!thread() || !s.installed || !s.client || !s.active || count <= 0) return;
    if (!std::equal(MovePlanePrefix.begin(), MovePlanePrefix.end(), s.base + MovePlaneRva)) { static bool once = false; if (!once) { once = true; note("world_profile_mismatch", "\"site\":\"move_plane\""); } return; }
    scanPlatforms(); // capture initial map-load floor heights (floorOrigZ) before MovePlane adjusts any sector
    using MovePlane = void(__fastcall*)(void*, bool, float);
    static unsigned logged = 0;
    for (int i = 0; i < count; ++i) {
        const auto& h = in[i];
        auto* sec = sectorAt(h.sector);
        auto* floorFace = sec ? read<Byte*>(sec, 0x68) : nullptr;
        auto* ceilFace = sec ? read<Byte*>(sec, 0x70) : nullptr;
        if (!sec || !floorFace || !ceilFace) continue;
        if (read<Byte>(sec, 0x14) & 4) { sectorBusySince[h.sector] = s.ticks; continue; } // its own door/lift moves now: let it finish
        const auto busy = sectorBusySince.find(h.sector);
        if (busy != sectorBusySince.end() && s.ticks - busy->second < 90) continue;
        const auto p = probe(h.sector);
        const float nfz = read<float>(floorFace, 0x14), ncz = read<float>(ceilFace, 0x14);
        const float dzf = planeMoveDelta(p.floorD, h.floor, nfz);
        const float dzc = planeMoveDelta(p.ceilingD, h.ceiling, ncz);
        if (dzf == 0.0f && dzc == 0.0f) continue;
        if (dzf != 0.0f) reinterpret_cast<MovePlane>(s.base + MovePlaneRva)(sec, false, dzf);
        if (dzc != 0.0f) reinterpret_cast<MovePlane>(s.base + MovePlaneRva)(sec, true, dzc);
        if (++logged <= 60) note("world_sector_corrected", "\"sector\":%d,\"floor\":[%.1f,%.1f],\"ceiling\":[%.1f,%.1f]", h.sector, p.floorD, h.floor, p.ceilingD, h.ceiling);
    }
}
int collectPlatforms(Platform* out, int max) {
    if (!thread() || !s.installed || s.client) return 0;
    scanPlatforms();
    int n = 0;
    for (const int sec : s.floatSectors) if (n < max) if (auto* p = sectorThinker(sec, FloatingVtable)) out[n++] = {static_cast<std::int16_t>(sec), 1, static_cast<std::uint32_t>(read<int>(p, 0xe8))};
    for (const int sec : s.padSectors) if (n < max) if (auto* p = sectorThinker(sec, DropPadVtable)) out[n++] = {static_cast<std::int16_t>(sec), 2, static_cast<std::uint32_t>(read<int>(p, 0xf0))};
    for (const auto& fe : s.floorEvents) {
        if (n >= max) break;
        auto* fm = sectorThinker(fe.sector, FloorMoverVtable);
        out[n++] = {static_cast<std::int16_t>(fe.sector), 4, fm ? static_cast<std::uint32_t>(read<int>(fm, 0xdc)) : 0u};
    }
    if (n < max && !s.lasers.empty()) {
        Laser ls[128];
        const int lc = collectLasers(ls, (std::min)(128, max - n));
        for (int i = 0; i < lc && n < max; ++i) out[n++] = {ls[i].id, 3, packLaser(ls[i].active, ls[i].timer)};
    }
    return n;
}
void applyPlatforms(const Platform* in, int count) {
    if (!thread() || !s.installed || !s.client || !s.active) return;
    static unsigned logged = 0;
    for (int i = 0; i < count; ++i) {
        const auto& p = in[i];
        if (p.kind == 1) {
            auto* fp = sectorThinker(p.sector, FloatingVtable);
            if (!fp) continue;
            const int local = read<int>(fp, 0xe8), host = static_cast<int>(p.value);
            if (std::abs(local - host) <= 6) continue;
            *reinterpret_cast<int*>(fp + 0xe8) = host + 3; // ~ полпути сети; следующий тик платформы сам передвинет сектор на разницу
            if (++logged <= 40) note("world_platform_synced", "\"sector\":%d,\"local_tick\":%d,\"host_tick\":%d", p.sector, local, host);
        } else if (p.kind == 2) {
            auto* pad = sectorThinker(p.sector, DropPadVtable);
            if (!pad) continue;
            const int local = read<int>(pad, 0xf0), host = static_cast<int>(p.value);
            if (local == 0 && (host == 4 || host == 1 || host == 2)) padMove(pad, 4, 8);      // у хоста площадка пошла вниз: запустить (отсчёт и падение — сама)
            else if (local == 2 && (host == 3 || host == 0)) padMove(pad, 3, 6);            // у хоста поднята рычагом: поднять
            else continue;
            if (++logged <= 40) note("world_drop_pad_synced", "\"sector\":%d,\"local_state\":%d,\"host_state\":%d", p.sector, local, host);
        } else if (p.kind == 3) {
            bool active = false; float timer = 0.0f;
            unpackLaser(p.value, active, timer);
            applyLaser(p.sector, active, timer, false);
        } else if (p.kind == 4) {
            const auto gr = s.floorGrace.find(p.sector);
            if (gr != s.floorGrace.end() && s.ticks - gr->second < 60) continue;
            const int host = static_cast<int>(p.value);
            const bool hostDown = host == 1 || host == 3;
            if (auto* fm = sectorThinker(p.sector, FloorMoverVtable)) {
                const int local = read<int>(fm, 0xdc);
                const bool localDown = local == 1 || local == 3;
                if (localDown != hostDown && toggleFloorProfileOk()) {
                    reinterpret_cast<void(__fastcall*)(void*)>(s.base + ToggleFloorRva)(fm);
                    if (++logged <= 40) note("world_floor_synced", "\"sector\":%d,\"local_state\":%d,\"host_state\":%d", p.sector, local, host);
                }
            } else if (hostDown) {
                scanPlatforms();
                const bool isPlate23 = std::any_of(s.floorEvents.begin(), s.floorEvents.end(),
                    [&](const State::FloorEvent& f) { return f.sector == p.sector && f.type == 23; });
                auto* sec = isPlate23 ? sectorAt(p.sector) : nullptr;
                if (sec && !(read<Byte>(sec, 0x14) & 4)) {
                    applyMover(Mover{static_cast<std::uint8_t>(ClassFloor), 23, p.sector});
                    // If applySectors already lowered this plate before Platform kind 4 arrived, kexSlaveMoverFloor::Spawn
                    // captured the lowered floor as startZ (+0xd0). Restore map-load origFloorZ so a later ToggleFloor reset rises back up.
                    if (auto* spawnedFm = sectorThinker(p.sector, FloorMoverVtable)) {
                        const auto oz = s.floorOrigZ.find(p.sector);
                        if (oz != s.floorOrigZ.end() && std::isfinite(oz->second))
                            *reinterpret_cast<float*>(spawnedFm + 0xd0) = oz->second;
                    }
                    if (++logged <= 40) note("world_floor_synced", "\"sector\":%d,\"local_state\":0,\"host_state\":%d,\"spawned\":true", p.sector, host);
                }
            }
        }
    }
}
void resetWorld() {
    sectorBusySince.clear(); sectorEverMoved.clear(); mirrors.clear(); deadMirrors.clear(); dynAiSeen.clear(); s.enemyHostSeen.clear();
    if (!thread()) return;
    s.switchOpHead = s.switchOpCount = 0; s.resetSuppressedLogged = 0;
    s.lasers.clear(); s.laserHead = s.laserCount = 0; s.laserGrace.clear(); s.floorGrace.clear(); s.floorOrigZ.clear();
    s.platformsScanned = false; s.floatSectors.clear(); s.padSectors.clear(); s.floorEvents.clear();
    s.enemySeen.clear(); s.goneHead = s.goneCount = 0; s.pickupHead = s.pickupCount = 0;
    hostDynIds.clear(); hostProjIds.clear(); dynSeen.clear(); dynMine.clear(); dynHold.clear();
    s.enemyDeadAt.clear(); s.spawnerFired.clear(); s.deathHead = s.deathCount = 0;
    for (auto& l : s.lifts) l.sector = -1;
    s.doors.clear(); s.reopen.clear();
    s.pickupAsked.clear(); s.touchAsked.clear(); s.touchHead = s.touchCount = 0; s.hitHead = s.hitCount = 0; s.selfHead = s.selfCount = 0;
    s.lastCheckpoint = -1; s.cpHead = s.cpCount = 0;
    s.respawns.clear(); s.backHead = s.backCount = 0; s.teamHead = s.teamCount = 0; s.killHead = s.killCount = 0; // the map actor numbers were this level's
}
void debugFireball(Byte* target) {
    static bool read_env = false; static float dist = 300, speed = 500; static bool on = false; static std::uint64_t last = 0, ticks = 0; static int ownerId = -1;
    if (!read_env) {
        read_env = true; char v[48]{};
        if (GetEnvironmentVariableA("PSE_DEBUG_FIREBALL", v, sizeof(v))) { on = true; sscanf_s(v, "%f,%f", &dist, &speed); }
        if (GetEnvironmentVariableA("PSE_DEBUG_FIREBALL_OWNER", v, sizeof(v))) ownerId = std::atoi(v); // the map enemy that "fires" it (as an Anubis does)
    }
    if (!on || !thread() || !s.installed || !target) return;
    ++ticks;
    char file[400]{};
    if (GetEnvironmentVariableA("PSE_DEBUG_FIREBALL_FILE", file, sizeof(file)) && GetFileAttributesA(file) == INVALID_FILE_ATTRIBUTES) return;
    if (ticks - last < 90) return;
    last = ticks;
    buildProjDefs();
    if (!projProfile()) return;
    if (ownerId >= 0) {
        // Like an enemy's own shot: the fireball appears INSIDE the enemy, owned by it (so it does not hit its shooter), and flies at the target.
        Byte* owner = nullptr;
        forEachActor([&](Byte* a, int) { if (read<Byte*>(a) != s.base + AiVtable || read<int>(a, 0x180) != ownerId || read<Byte>(a, 0x40) || read<std::int16_t>(a, 0x17a) <= 0) return false; owner = a; return true; });
        if (!owner) return;
        const float from[3]{read<float>(owner, 0x18), read<float>(owner, 0x1c), read<float>(owner, 0x20) + 48.0f};
        float dx = read<float>(target, 0x18) - from[0], dy = read<float>(target, 0x1c) - from[1], dz = read<float>(target, 0x20) + 48.0f - from[2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (!(len > 1.0f)) return;
        dx /= len; dy /= len; dz /= len;
        auto* shot = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, 18, from, std::atan2(dx, dy), read<int>(owner, 0x3c)));
        if (!shot) { note("world_debug_fireball", "\"ok\":false,\"owner\":%d", ownerId); return; }
        *reinterpret_cast<float*>(shot + 0xe0) = dx * speed; *reinterpret_cast<float*>(shot + 0xe4) = dy * speed; *reinterpret_cast<float*>(shot + 0xe8) = dz * speed;
        const bool linked = linkOwner(shot, owner);
        note("world_debug_fireball", "\"ok\":true,\"owner\":%d,\"linked\":%s,\"owner_hp\":%d,\"pos\":[%.0f,%.0f,%.0f],\"speed\":%.0f", ownerId, linked ? "true" : "false",
             static_cast<int>(read<std::int16_t>(owner, 0x17a)), from[0], from[1], from[2], speed);
        return;
    }
    const float yaw = read<float>(target, 0x38), fx = std::sin(yaw), fy = std::cos(yaw);
    const float pos[3]{read<float>(target, 0x18) + fx * dist, read<float>(target, 0x1c) + fy * dist, read<float>(target, 0x20) + 48.0f};
    const int sector = read<int>(target, 0x3c);
    auto* a = static_cast<Byte*>(reinterpret_cast<void*(__fastcall*)(void*, int, const float*, float, int)>(s.base + SpawnActorRva)(s.base + FactoryRva, 18, pos, yaw + 3.14159265f, sector));
    if (!a) { note("world_debug_fireball", "\"ok\":false"); return; }
    *reinterpret_cast<float*>(a + 0xe0) = -fx * speed; *reinterpret_cast<float*>(a + 0xe4) = -fy * speed; *reinterpret_cast<float*>(a + 0xe8) = 0;
    note("world_debug_fireball", "\"ok\":true,\"pos\":[%.0f,%.0f,%.0f],\"speed\":%.0f", pos[0], pos[1], pos[2], speed);
}

void census(const char* why) {
    if (!thread() || !s.installed) return;
    {   // События карты (mapEvent_t, 8 байт: type, sector): двери/лифты и где они.
        const auto nev = read<std::uint64_t>(s.base, 0xa459d0);
        auto* ev = read<Byte*>(s.base, 0xa459c8);
        note("world_events_begin", "\"count\":%llu", nev);
        for (std::uint64_t i = 0; ev && i < nev && i < 2000; ++i) {
            const auto type = read<std::int16_t>(ev + i * 8), sector = read<std::int16_t>(ev + i * 8, 2);
            auto* sec = sectorAt(sector);
            if (!sec) continue;
            if (type == 1 || type == 0x15) { // где стоять у двери/лифта: соседние сектора (портальные стены) с границами и полом
                const auto first = read<std::uint16_t>(sec), last = read<std::uint16_t>(sec, 2);
                auto* faces = read<Byte*>(s.base, 0xa45980);
                int seen[8]{}; int n = 0;
                for (unsigned f = first; faces && f <= last && f - first < 64 && n < 8; ++f) {
                    const int nb = read<std::int16_t>(faces + static_cast<std::size_t>(f) * 0x108, 6);
                    bool dup = nb < 0 || nb == sector;
                    for (int k = 0; k < n; ++k) dup = dup || seen[k] == nb;
                    if (dup) continue;
                    seen[n++] = nb;
                    if (auto* b = sectorAt(nb)) {
                        const auto pr = probe(nb);
                        note("world_event_neighbor", "\"door_sector\":%d,\"sector\":%d,\"floor_d\":%.0f,\"ceiling_d\":%.0f,\"bounds\":[%.0f,%.0f,%.0f,%.0f,%.0f,%.0f]", sector, nb, pr.floorD, pr.ceilingD,
                             read<float>(b, 0x18), read<float>(b, 0x1c), read<float>(b, 0x20), read<float>(b, 0x24), read<float>(b, 0x28), read<float>(b, 0x2c));
                    }
                }
            }
            note("world_event", "\"idx\":%llu,\"type\":%d,\"sector\":%d,\"flags\":%u,\"bounds\":[%.0f,%.0f,%.0f,%.0f,%.0f,%.0f]", i, type, sector, read<std::uint16_t>(sec, 0x14),
                 read<float>(sec, 0x18), read<float>(sec, 0x1c), read<float>(sec, 0x20), read<float>(sec, 0x24), read<float>(sec, 0x28), read<float>(sec, 0x2c));
        }
    }
    unsigned n = 0;
    note("world_census_begin", "\"why\":\"%s\",\"sectors\":%llu", why, sectorCount());
    forEachActor([&](Byte* a, int sector) {
        if (++n > 900) return true;
        const auto* def = read<Byte*>(a, 0x170);
        note("world_actor", "\"i\":%u,\"vt\":\"%x\",\"sector\":%d,\"pos\":[%.1f,%.1f,%.1f],\"yaw\":%.2f,\"hp\":%d,\"flags\":\"%x\",\"f1c0\":\"%x\",\"spawn_id\":%d,\"def\":\"%p\",\"ai1d8\":\"%x\"",
             n, static_cast<unsigned>(read<Byte*>(a) - s.base), sector, read<float>(a, 0x18), read<float>(a, 0x1c), read<float>(a, 0x20), read<float>(a, 0x38),
             read<std::int16_t>(a, 0x17a), read<unsigned>(a, 0x16c), read<unsigned>(a, 0x1c0), read<int>(a, 0x180),
             static_cast<const void*>(def), read<unsigned>(a, 0x1d8));
        return false;
    });
    note("world_census_end", "\"why\":\"%s\",\"actors\":%u", why, n);
}

// ---- 2026-11-21: full health / full ammo come back, team items, the host's equipment for a late joiner, kills ----------------------------------
namespace {
// The engine's own map spawn: actor factory (0x5a10a0) vtable +0x20 = 0x1d41f0 (the level loader's call for every map actor record of 0xa459e0:
// type, sector, x, y, z, tag, params (difficulty bits), angle): definition, position, angle, sector link, map number +0x180 = record index,
// OnSpawn. Runs only inside the world tick (what it spawns waits for the end-of-tick drain, like everything spawned during play).
constexpr std::uint32_t SpawnMapActorRva = 0x1d41f0;
constexpr std::array<Byte, 16> SpawnMapActorPrefix{0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x20, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x60};
bool mapActorPresent(int id) {
    bool present = false;
    forEachActor([&](Byte* a, int) { if (read<int>(a, 0x180) != id || read<Byte>(a, 0x40)) return false; present = true; return true; });
    return present;
}
Byte* spawnMapActor(int id, std::int16_t type, const char*& why) {
    why = "ok";
    auto* factory = s.base + FactoryRva; auto** vt = read<Byte**>(factory);
    if (!vt || vt[4] != s.base + SpawnMapActorRva || !std::equal(SpawnMapActorPrefix.begin(), SpawnMapActorPrefix.end(), s.base + SpawnMapActorRva)) { why = "profile"; return nullptr; }
    auto* table = read<Byte*>(s.base, MapActorsRva); const auto count = read<std::uint64_t>(s.base, MapActorCountRva);
    if (!table || id < 0 || static_cast<std::uint64_t>(id) >= count || count > 100000) { why = "range"; return nullptr; }
    const Byte* entry = table + static_cast<std::size_t>(id) * MapActorStride;
    if (read<std::int16_t>(entry) != type || read<std::int16_t>(entry, 2) < 0) { why = "record"; return nullptr; }
    if (mapActorPresent(id)) { why = "present"; return nullptr; }
    auto* a = reinterpret_cast<Byte*(__fastcall*)(void*, const void*)>(s.base + SpawnMapActorRva)(factory, entry);
    if (!a) { why = "refused"; return nullptr; } // e.g. not on this difficulty
    if (read<int>(a, 0x180) != id) why = "number";
    return a;
}
// Bits of a Player kept by the stock pickups (TeamClasses): read/write by the field width.
std::uint32_t bitsOf(const Byte* player, const TeamClass& c) { return c.width == 2 ? read<std::uint16_t>(player, c.field) : read<std::uint32_t>(player, c.field); }
void setBits(Byte* player, const TeamClass& c, std::uint32_t v) {
    if (c.width == 2) *reinterpret_cast<std::uint16_t*>(player + c.field) = static_cast<std::uint16_t>(v); else *reinterpret_cast<std::uint32_t*>(player + c.field) = v;
}
// An ankh for the client's own player without the health: mask +0x86 and count +0x84 as GiveAnkh 0x1e0910 sets them; the health (to the new
// maximum) comes from the host, where P14 gave the ankh to this player's body. Never a count the mask does not match.
bool grantAnkhBits(Byte* player, unsigned bit) {
    const auto mask = read<std::uint16_t>(player, 0x86); const auto count = read<std::int16_t>(player, 0x84);
    if (bit > 4 || (mask & (1u << bit))) return false;
    if ((mask & ~0x1fu) || count != static_cast<std::int16_t>(__popcnt(mask))) { note("world_team_ankh_skipped", "\"mask\":%u,\"count\":%d", mask, static_cast<int>(count)); return false; }
    *reinterpret_cast<std::uint16_t*>(player + 0x86) = static_cast<std::uint16_t>(mask | (1u << bit));
    *reinterpret_cast<std::int16_t*>(player + 0x84) = static_cast<std::int16_t>(count + 1);
    return true;
}
// After the team dolls changed: 28 of them unlock what the stock doll pickup unlocks then (0x1d9042: abilities +0x94 |= 2).
void dollBonus(Byte* player) { if (__popcnt(read<std::uint32_t>(player, 0xa4)) >= 28) *reinterpret_cast<std::uint32_t*>(player + 0x94) |= 2u; }
// The map items this machine's player owns now leave its world, as the item's own OnSpawn hides them when a level loads with them owned
// (0x1d8ca0 / 0x1d8980 / 0x1d90c0 / 0x1d8eb0). The artifact's level event (OnSpawn: 0x1be0b0(bit + 1000)) is not repeated here.
unsigned removeOwnedItems() {
    Byte* player = s.base + LocalPlayerRva; unsigned removed = 0;
    forEachActor([&](Byte* a, int) {
        const int cls = teamClassOf(a);
        if (cls < 0 || read<Byte>(a, 0x40) || read<int>(a, 0x180) < 0) return false;
        const auto* def = read<const Byte*>(a, 0x170);
        const int bit = def ? read<int>(def, 0x144) : -1;
        if (bit >= 0 && bit < TeamClasses[cls].bits && (bitsOf(player, TeamClasses[cls]) & (1u << bit))) { removeActor(a); ++removed; }
        return false;
    });
    return removed;
}
}
void tickRespawns() {
    if (!thread() || !s.installed || s.client) return;
    ++s.respawnClock;
    for (std::size_t i = 0; i < s.respawns.size();) {
        if (s.respawns[i].due > s.respawnClock) { ++i; continue; }
        const auto r = s.respawns[i]; s.respawns.erase(s.respawns.begin() + static_cast<std::ptrdiff_t>(i));
        const char* why = "";
        Byte* a = spawnMapActor(r.id, r.type, why);
        if (a && s.backCount < s.backQueue.size()) s.backQueue[(s.backHead + s.backCount++) % s.backQueue.size()] = r.id;
        if (++s.respawnLogged <= 60) note("world_item_respawned", "\"id\":%d,\"type\":%d,\"result\":\"%s\"", r.id, static_cast<int>(r.type), why);
    }
}
int popItemBack() {
    if (!s.backCount) return -1;
    const int id = s.backQueue[s.backHead]; s.backHead = (s.backHead + 1) % s.backQueue.size(); --s.backCount;
    return id;
}
bool applyItemBack(int id) {
    if (!thread() || !s.installed || !s.client || !s.active || id < 0) return false;
    auto* table = read<Byte*>(s.base, MapActorsRva);
    if (!table || static_cast<std::uint64_t>(id) >= read<std::uint64_t>(s.base, MapActorCountRva)) return false;
    const auto type = read<std::int16_t>(table + static_cast<std::size_t>(id) * MapActorStride);
    if (!respawnType(type)) return false;
    const char* why = "";
    Byte* a = spawnMapActor(id, type, why);
    s.pickupAsked.erase(id);
    static unsigned logged = 0; if (++logged <= 60) note("world_item_back_applied", "\"id\":%d,\"type\":%d,\"result\":\"%s\"", id, static_cast<int>(type), why);
    return a != nullptr;
}
bool popTeamItem(TeamItem& out) {
    if (!s.teamCount) return false;
    out = s.teamQueue[s.teamHead]; s.teamHead = (s.teamHead + 1) % s.teamQueue.size(); --s.teamCount;
    return true;
}
bool teamOwned(const unsigned char* player, std::uint8_t kind, std::uint8_t bit) {
    const int cls = teamClassOfKind(kind);
    return player && cls >= 0 && bit < TeamClasses[cls].bits && (bitsOf(player, TeamClasses[cls]) & (1u << bit)) != 0;
}
bool teamGrant(unsigned char* player, std::uint8_t kind, std::uint8_t bit) {
    const int cls = teamClassOfKind(kind);
    if (!thread() || !player || cls < 0 || kind == TeamAnkh || bit >= TeamClasses[cls].bits) return false;
    const auto& c = TeamClasses[cls];
    const auto v = bitsOf(player, c);
    if (v & (1u << bit)) return false;
    setBits(player, c, v | (1u << bit));
    if (kind == TeamDoll) dollBonus(player);
    return true;
}
void pickupNotice(const void* defp, Byte* puppet) {
    const auto* def = static_cast<const Byte*>(defp);
    if (!thread() || !s.installed || !def || !puppet) return;
    // The feedback part of consume (0x1d8360), checked against its body (the entry is hooked on the host): message def+0x110 / +0x118 through HUD
    // vtable +0x18 (0x1d839d..0x1d83d1), the pickup flash HUD +0x28 (0x1d8448..); the sound def+0xf8 when def+0x100 is set.
    constexpr std::array<Byte, 0x34> Message{0x48, 0x8b, 0x97, 0x70, 0x01, 0x00, 0x00, 0x48, 0x83, 0xba, 0x18, 0x01, 0x00, 0x00, 0x00, 0x76, 0x23, 0x48, 0x8b, 0x05,
        0x6b, 0xba, 0x86, 0x00, 0x48, 0x8b, 0x92, 0x10, 0x01, 0x00, 0x00, 0x48, 0x8b, 0x58, 0x18, 0xe8, 0xdb, 0x0e, 0xee, 0xff, 0x48, 0x8b, 0xd0, 0x48, 0x8d, 0x0d, 0x51,
        0xba, 0x86, 0x00, 0xff, 0xd3};
    constexpr std::array<Byte, 0x11> Flash{0x48, 0x8b, 0x05, 0xd1, 0xb9, 0x86, 0x00, 0x48, 0x8d, 0x0d, 0xca, 0xb9, 0x86, 0x00, 0xff, 0x50, 0x28};
    if (!std::equal(Message.begin(), Message.end(), s.base + 0x1d839d) || !std::equal(Flash.begin(), Flash.end(), s.base + 0x1d8448)) { note("world_pickup_notice_skipped", "\"reason\":\"profile\""); return; }
    auto* hud = s.base + HudObjectRva; auto** vt = read<Byte**>(hud);
    if (vt && (reinterpret_cast<Byte*>(vt) < s.base + 0x482000 || reinterpret_cast<Byte*>(vt) >= s.base + 0x59f000)) vt = nullptr; // HUD not built
    if (read<std::uint64_t>(def, 0x100) && read<const char*>(def, 0xf8) && s.playSound) {
        s.soundReplay = true; // not one of this player's own sounds for the others
        reinterpret_cast<PlaySoundFn>(s.base + PlaySoundRva)(puppet, read<const char*>(def, 0xf8), false);
        s.soundReplay = false;
    }
    if (vt && read<std::uint64_t>(def, 0x118) && read<const char*>(def, 0x110)) {
        const auto* text = reinterpret_cast<const char*(__fastcall*)(void*, const char*)>(s.base + 0xb92a0)(nullptr, read<const char*>(def, 0x110));
        reinterpret_cast<void(__fastcall*)(void*, const char*)>(vt[3])(hud, text);
    }
    if (vt) reinterpret_cast<void(__fastcall*)(void*)>(vt[5])(hud);
}
void applyTeamItem(const TeamItem& t, bool live) {
    if (!thread() || !s.installed || !s.client || !s.active) return;
    const int cls = teamClassOfKind(t.kind);
    if (cls < 0 || t.bit >= TeamClasses[cls].bits) return;
    Byte* target = nullptr;
    if (t.id >= 0) forEachActor([&](Byte* a, int) { if (read<int>(a, 0x180) != t.id || read<Byte>(a, 0x40) || teamClassOf(a) != cls) return false; target = a; return true; });
    Byte* player = s.base + LocalPlayerRva;
    const bool granted = t.kind == TeamAnkh ? grantAnkhBits(player, t.bit) : teamGrant(player, t.kind, t.bit);
    const auto* def = target ? read<const Byte*>(target, 0x170) : nullptr;
    const bool notice = live && granted && def && s.ownActor && read<std::int16_t>(s.ownActor, 0x17a) > 0;
    if (notice) pickupNotice(def, s.ownActor);
    if (target) removeActor(target);
    if (++s.teamLogged <= 60) note("world_team_item_applied", "\"id\":%d,\"kind\":%u,\"bit\":%u,\"live\":%s,\"found\":%s,\"granted\":%s,\"notice\":%s", t.id, static_cast<unsigned>(t.kind),
        static_cast<unsigned>(t.bit), live ? "true" : "false", target ? "true" : "false", granted ? "true" : "false", notice ? "true" : "false");
}
bool applyEquip(unsigned kind, std::uint32_t mask) {
    if (!thread() || !s.installed || !s.client || !s.active) return false;
    Byte* player = s.base + LocalPlayerRva; bool changed = false;
    switch (kind) {
    case 1: { const auto& c = TeamClasses[ArtifactClass]; const auto v = bitsOf(player, c); const auto want = v | (mask & 0x3fu); if (want != v) { setBits(player, c, want); changed = true; } break; }
    case 2: for (unsigned b = 0; b < 5; ++b) if ((mask & (1u << b)) && grantAnkhBits(player, b)) changed = true; break;
    case 3: for (unsigned b = 0; b < 31; ++b) if ((mask & (1u << b)) && teamGrant(player, TeamDoll, static_cast<std::uint8_t>(b))) changed = true; break;
    case 4: for (unsigned b = 0; b < 8; ++b) if ((mask & (1u << b)) && teamGrant(player, TeamQuest, static_cast<std::uint8_t>(b))) changed = true; break;
    default: return false;
    }
    const unsigned removed = changed ? removeOwnedItems() : 0;
    note("world_equip_applied", "\"kind\":%u,\"mask\":%u,\"changed\":%s,\"items_removed\":%u", kind, mask, changed ? "true" : "false", removed);
    return changed;
}
bool popKill(unsigned& slot) {
    if (!s.killCount) return false;
    slot = s.killQueue[s.killHead]; s.killHead = (s.killHead + 1) % s.killQueue.size(); --s.killCount;
    return true;
}
}
