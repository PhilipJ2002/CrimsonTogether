// Crimson Together launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;

namespace Cdmp.Launcher;

/// <summary>
/// The launcher's languages. English is the key: T("Install") gives the text in the chosen language, or the
/// English one when there is no translation yet, so a new English line never shows up blank. Our testers are
/// mostly Korean and Spanish speakers; more languages are one more column in <see cref="Table"/>.
/// </summary>
internal static class L
{
    public static readonly (string Code, string Name)[] Languages = [("en", "English"), ("es", "Español"), ("ko", "한국어")];

    /// <summary>"en", "es" or "ko".</summary>
    public static string Current { get; private set; } = "en";

    /// <summary>Sets the language from the setting ("" = Windows' language when we have it, else English).</summary>
    public static void Use(string? setting)
    {
        var want = string.IsNullOrWhiteSpace(setting) ? CultureInfo.CurrentUICulture.TwoLetterISOLanguageName : setting.Trim().ToLowerInvariant();
        Current = Languages.Any(l => l.Code == want) ? want : "en";
    }

    public static string T(string english)
    {
        if (Current == "en" || !Table.TryGetValue(english, out var row)) return english;
        var text = Current switch { "es" => row.Es, "ko" => row.Ko, _ => null };
        return string.IsNullOrEmpty(text) ? english : text;
    }

    public static string F(string englishFormat, params object[] args) => string.Format(CultureInfo.CurrentCulture, T(englishFormat), args);

    /// <summary>Every English text with a translation. Keep them short: Spanish is about a third longer than English.</summary>
    internal static readonly Dictionary<string, (string Es, string Ko)> Table = new()
    {
        ["Game"] = ("Juego", "게임"),
        ["Your name"] = ("Tu nombre", "이름"),
        ["Play"] = ("Jugar", "플레이"),
        ["Install"] = ("Instalar", "설치"),
        ["Remove"] = ("Quitar", "제거"),
        ["Turn off"] = ("Apagar", "끄기"),
        ["Turn on"] = ("Encender", "켜기"),
        ["Join a friend"] = ("Unirse a un amigo", "친구에게 참가"),
        ["New code"] = ("Nuevo código", "새 코드"),
        ["Co-op settings"] = ("Ajustes co-op", "협동 설정"),
        ["Caps Lock"] = ("Bloq Mayús", "Caps Lock"),
        ["Much tougher x2"] = ("Mucho más duros x2", "훨씬 강함 x2"),
        ["Refresh"] = ("Actualizar", "새로고침"),
        ["Language"] = ("Idioma", "언어"),
        ["Players"] = ("Jugadores", "인원"),
        ["Name in the list"] = ("Nombre en la lista", "목록에 표시할 이름"),
        ["Paste the code your friend sent you."] = ("Pega el código que te envió tu amigo.", "친구가 보낸 코드를 붙여 넣으세요."),
        ["That doesn't look like a code yet (16 letters and numbers)."] =
            ("Eso aún no parece un código (16 letras y números).", "아직 올바른 코드가 아닙니다 (영문자와 숫자 16자)."),
        ["Mod {0} installed"] = ("Mod {0} instalado", "모드 {0} 설치됨"),
        ["Mod not installed (Start installs it)"] = ("Mod no instalado (Iniciar lo instala)", "모드 미설치 (시작하면 설치됨)"),
        ["Mod turned off: the game starts without co-op. Your settings are kept."] =
            ("Mod apagado: el juego se inicia sin cooperativo. Tu configuración se conserva.", "모드 꺼짐: 게임이 협동 없이 시작됩니다. 설정은 유지됩니다."),
        ["Guide and source"] = ("Guía y código", "가이드와 소스"),
        ["Mouse 4"] = ("Ratón 4", "마우스 4"),
        ["Mouse 5"] = ("Ratón 5", "마우스 5"),
        ["Normal"] = ("Normal", "보통"),
        ["Tougher x1.5"] = ("Más duros x1,5", "더 강함 x1.5"),
        ["Both turn it on."] = ("Los dos lo activáis.", "두 사람 모두 켜야 합니다."),
        ["Each on their own PC. With only one, nothing is shared."] = ("Cada uno en su PC. Si solo lo activa uno, no se comparte nada.", "각자 자기 PC에서 켭니다. 한 명만 켜면 아무것도 공유되지 않습니다."),
        ["Who hosts?"] = ("¿Quién hace de anfitrión?", "누가 호스트를 맡나요?"),
        ["It must be the one who is less far in the story."] = ("Tiene que ser quien vaya más atrás en la historia.", "스토리 진행이 덜 된 사람이 맡아야 합니다."),
        ["The host leads the story."] = ("El anfitrión lleva la historia.", "스토리는 호스트가 이끕니다."),
        ["Quest steps the host does also count for the guest, not the other way round. Boss fights count for both."] =
            ("Los pasos de misión que hace el anfitrión también cuentan para el invitado, no al revés. Los jefes cuentan para los dos.",
             "호스트가 진행한 퀘스트 단계는 게스트에게도 적용되지만 반대는 아닙니다. 보스전은 두 사람 모두에게 적용됩니다."),
        ["It changes your own save."] = ("Cambia tu propia partida guardada.", "내 세이브가 바뀝니다."),
        ["Both saves are backed up by themselves before sharing starts."] = ("Las dos partidas se copian solas antes de empezar a compartir.", "공유가 시작되기 전에 두 사람의 세이브가 자동으로 백업됩니다."),
        ["New and hardly tested. Try it first on a save you can lose."] =
            ("Nuevo y casi sin probar. Pruébalo antes con una partida que puedas perder.",
             "새 기능이라 거의 테스트되지 않았습니다. 먼저 잃어도 되는 세이브로 해 보세요."),
        ["Changes on this page only count after you start the game from this launcher, not from Steam."] =
            ("Los cambios de esta página solo cuentan si inicias el juego desde este launcher, no desde Steam.",
             "이 페이지의 변경 사항은 Steam이 아니라 이 런처에서 게임을 시작해야 적용됩니다."),
        ["{0} on both PCs"] = ("{0} en los dos PC", "두 PC 모두 {0}"),
        ["Not the same"] = ("No es igual", "서로 다름"),
        ["The same"] = ("Igual", "같음"),
        ["{0} has an older mod. Send {0} your launcher file."] = ("{0} tiene un mod más antiguo. Envía a {0} tu archivo del launcher.", "{0} 님의 모드가 더 오래되었습니다. {0} 님에게 내 런처 파일을 보내세요."),
        ["{0} has a newer mod. Ask {0} for the launcher file."] = ("{0} tiene un mod más nuevo. Pide a {0} el archivo del launcher.", "{0} 님의 모드가 더 최신입니다. {0} 님에게 런처 파일을 요청하세요."),
        ["Your mods are two different builds. Send {0} your launcher file."] =
            ("Vuestros mods son dos versiones distintas. Envía a {0} tu archivo del launcher.",
             "두 사람의 모드 빌드가 다릅니다. {0} 님에게 내 런처 파일을 보내세요."),
        ["Your mods are two different builds. Ask {0} for the launcher file."] =
            ("Vuestros mods son dos versiones distintas. Pide a {0} el archivo del launcher.",
             "두 사람의 모드 빌드가 다릅니다. {0} 님에게 런처 파일을 요청하세요."),
        ["Not found"] = ("No encontrado", "찾을 수 없음"),
        ["Too old"] = ("Muy antiguo", "너무 오래됨"),
        ["Too new"] = ("Muy nuevo", "너무 최신"),
        ["Your game was not found. Pick its folder under This PC."] = ("No se encontró tu juego. Elige su carpeta en Este PC.", "게임을 찾을 수 없습니다. 이 PC에서 게임 폴더를 선택하세요."),
        ["{0}'s game was not found. {0} picks its folder under This PC."] =
            ("No se encontró el juego de {0}. {0} elige su carpeta en Este PC.",
             "{0} 님의 게임을 찾을 수 없습니다. {0} 님이 이 PC에서 게임 폴더를 선택해야 합니다."),
        ["Your game is too old for the mod. Let Steam update it."] = ("Tu juego es demasiado antiguo para el mod. Deja que Steam lo actualice.", "게임 버전이 모드보다 오래되었습니다. Steam에서 업데이트하세요."),
        ["Both games are too old for the mod. Let Steam update them."] =
            ("Los dos juegos son demasiado antiguos para el mod. Dejad que Steam los actualice.",
             "두 게임 모두 모드보다 오래되었습니다. Steam에서 업데이트하세요."),
        ["Your game is newer than the mod. You need a new launcher file."] = ("Tu juego es más nuevo que el mod. Necesitas un archivo nuevo del launcher.", "게임이 모드보다 최신입니다. 새 런처 파일이 필요합니다."),
        ["Your game is newer than the mod. You both need a new launcher file."] =
            ("Tu juego es más nuevo que el mod. Los dos necesitáis un archivo nuevo del launcher.",
             "내 게임이 모드보다 최신입니다. 두 사람 모두 새 런처 파일이 필요합니다."),
        ["Your games are newer than the mod. You both need a new launcher file."] =
            ("Vuestros juegos son más nuevos que el mod. Los dos necesitáis un archivo nuevo del launcher.",
             "두 게임이 모드보다 최신입니다. 두 사람 모두 새 런처 파일이 필요합니다."),
        ["{0}'s game is newer than the mod. You both need a new launcher file."] =
            ("El juego de {0} es más nuevo que el mod. Los dos necesitáis un archivo nuevo del launcher.",
             "{0} 님의 게임이 모드보다 최신입니다. 두 사람 모두 새 런처 파일이 필요합니다."),
        ["Your game is older than {0}'s. Let Steam update it."] = ("Tu juego es más antiguo que el de {0}. Deja que Steam lo actualice.", "내 게임이 {0} 님의 게임보다 오래되었습니다. Steam에서 업데이트하세요."),
        ["{0}'s game is older than yours. {0} lets Steam update it."] =
            ("El juego de {0} es más antiguo que el tuyo. {0} deja que Steam lo actualice.",
             "{0} 님의 게임이 더 오래되었습니다. {0} 님이 Steam에서 업데이트해야 합니다."),
        ["Checking"] = ("Comprobando", "확인 중"),
        ["Good"] = ("Buena", "좋음"),
        ["Good for both"] = ("Buena para los dos", "둘 다 좋음"),
        ["Slow for you"] = ("Lenta para ti", "내 연결이 느림"),
        ["Slow for {0}"] = ("Lenta para {0}", "{0} 님의 연결이 느림"),
        ["Your connection is slow ({0} ms). You can play, but you will see each other late."] =
            ("Tu conexión es lenta ({0} ms). Podéis jugar, pero os veréis con retraso.",
             "내 연결이 느립니다 ({0} ms). 플레이할 수는 있지만 서로 늦게 보입니다."),
        ["{0}'s connection is slow ({1} ms). You can play, but you will see each other late."] =
            ("La conexión de {0} es lenta ({1} ms). Podéis jugar, pero os veréis con retraso.",
             "{0} 님의 연결이 느립니다 ({1} ms). 플레이할 수는 있지만 서로 늦게 보입니다."),
        ["Not shared"] = ("No se comparten", "공유 안 함"),
        ["Shared"] = ("Compartidas", "공유함"),
        ["On for you"] = ("Activado en tu PC", "나는 켬"),
        ["Off for you"] = ("Apagado en tu PC", "나는 끔"),
        ["On for both"] = ("Activado en los dos", "둘 다 켬"),
        ["Off for both"] = ("Apagado en los dos", "둘 다 끔"),
        ["Only you"] = ("Solo tú", "나만"),
        ["Only {0}"] = ("Solo {0}", "{0} 님만"),
        ["You turned sharing on, {0} did not, so nothing is shared. Turn yours off, or ask {0} to turn it on."] =
            ("Tú activaste compartir y {0} no, así que no se comparte nada. Apágalo, o pide a {0} que lo active.",
             "나는 공유를 켰지만 {0} 님은 켜지 않아 아무것도 공유되지 않습니다. 내 설정을 끄거나 {0} 님에게 켜 달라고 하세요."),
        ["{0} wants to share quests and boss fights. It changes your own save. Turn yours on only if you want that too."] =
            ("{0} quiere compartir misiones y jefes. Eso cambia tu propia partida guardada. Actívalo solo si tú también quieres.",
             "{0} 님이 퀘스트와 보스전을 공유하려고 합니다. 내 세이브가 바뀝니다. 나도 원할 때만 켜세요."),
        ["You have {0}, {1} has {2}. Both should have the same."] = ("Tú tienes {0} y {1} tiene {2}. Deberíais tener lo mismo.", "나는 {0}, {1} 님은 {2}입니다. 둘이 같아야 합니다."),
        ["Voice chat in the game only works when both turn it on."] = ("El chat de voz del juego solo funciona si lo activáis los dos.", "게임 음성 채팅은 두 사람 모두 켜야 작동합니다."),
        ["The code is complete."] = ("El código está completo.", "코드가 완성되었습니다."),
        ["Let's play Crimson Desert together. In the launcher, choose Join a friend and paste this code:"] =
            ("Vamos a jugar juntos a Crimson Desert. En el launcher, elige Unirse a un amigo y pega este código:",
             "Crimson Desert 같이 하자. 런처에서 친구에게 참가를 고르고 이 코드를 붙여 넣어:"),
        ["Your Crimson Desert is version {0}, but the mod needs {1}. Let Steam update the game."] =
            ("Tu Crimson Desert es la versión {0}, pero el mod necesita la {1}. Deja que Steam actualice el juego.",
             "Crimson Desert 버전이 {0}인데 모드에는 {1}이 필요합니다. Steam에서 게임을 업데이트하세요."),
        ["Your Crimson Desert is version {0}, but the mod only works with {1}. You need a new launcher file."] =
            ("Tu Crimson Desert es la versión {0}, pero el mod solo funciona con la {1}. Necesitas un archivo nuevo del launcher.",
             "Crimson Desert 버전이 {0}인데 모드는 {1}에서만 작동합니다. 새 런처 파일이 필요합니다."),
        ["Another build of the mod is installed ({0}). Start puts this launcher's {1} in its place."] =
            ("Hay otra versión del mod instalada ({0}). Al iniciar, este launcher pone la suya ({1}).",
             "다른 빌드의 모드가 설치되어 있습니다 ({0}). 시작하면 이 런처의 {1}(으)로 바뀝니다."),
        ["Other mod found: {0}. Gameplay mods must match on both PCs."] =
            ("Otro mod encontrado: {0}. Los mods que cambian el juego deben ser iguales en los dos PC.",
             "다른 모드 발견: {0}. 게임플레이 모드는 두 PC에서 같아야 합니다."),
        ["Other mods found: {0}. Gameplay mods must match on both PCs."] =
            ("Otros mods encontrados: {0}. Los mods que cambian el juego deben ser iguales en los dos PC.",
             "다른 모드 발견: {0}. 게임플레이 모드는 두 PC에서 같아야 합니다."),
        ["Crimson Desert was not found. Pick its folder under This PC."] = ("No se encontró Crimson Desert. Elige su carpeta en Este PC.", "Crimson Desert를 찾을 수 없습니다. 이 PC에서 게임 폴더를 선택하세요."),
        ["Crimson Desert is already open. Close it first."] = ("Crimson Desert ya está abierto. Ciérralo primero.", "Crimson Desert가 이미 실행 중입니다. 먼저 종료하세요."),
        ["Close Crimson Desert first (its files are locked while it runs)."] =
            ("Cierra primero Crimson Desert (sus archivos están bloqueados mientras se ejecuta).",
             "먼저 Crimson Desert를 종료하세요 (실행 중에는 파일이 잠깁니다)."),
        ["The game folder could not be read or changed ({0})."] = ("No se pudo leer o cambiar la carpeta del juego ({0}).", "게임 폴더를 읽거나 바꿀 수 없습니다 ({0})."),
        ["The mod is off. Turn it on first."] = ("El mod está apagado. Enciéndelo primero.", "모드가 꺼져 있습니다. 먼저 켜세요."),
        ["Enter your friend's code first."] = ("Escribe primero el código de tu amigo.", "먼저 친구의 코드를 입력하세요."),
        ["No {0} in that folder or its bin64 folder."] = ("No hay ningún {0} en esa carpeta ni en su carpeta bin64.", "그 폴더와 bin64 폴더에 {0} 파일이 없습니다."),
        ["Game found."] = ("Juego encontrado.", "게임을 찾았습니다."),
        ["Mod installed."] = ("Mod instalado.", "모드를 설치했습니다."),
        ["Mod turned on."] = ("Mod encendido.", "모드를 켰습니다."),
        ["Mod removed. Its settings and logs were kept."] = ("Mod quitado. Se conservan sus ajustes y registros.", "모드를 제거했습니다. 설정과 로그는 남아 있습니다."),
        ["Mod turned off. The game now starts without it, to play alone."] = ("Mod apagado. El juego se inicia ahora sin él, para jugar en solitario.", "모드를 껐습니다. 이제 게임이 모드 없이 시작되어 혼자 플레이할 수 있습니다."),
        ["Starting the game. You meet once you are both in the world."] = ("Iniciando el juego. Os encontraréis cuando estéis los dos en el mundo.", "게임을 시작합니다. 두 사람 모두 월드에 들어가면 만납니다."),
        ["Another co-op mod ({0}) was in the game folder. It is switched off now."] =
            ("Había otro mod cooperativo ({0}) en la carpeta del juego. Ya está desactivado.",
             "게임 폴더에 다른 협동 모드({0})가 있어서 껐습니다."),
        ["Couldn't start the game ({0})."] = ("No se pudo iniciar el juego ({0}).", "게임을 시작할 수 없습니다 ({0})."),
        ["Connection good"] = ("Conexión buena", "연결 좋음"),
        ["Connection slow ({0} ms)"] = ("Conexión lenta ({0} ms)", "연결 느림 ({0} ms)"),
        ["Checking the connection"] = ("Comprobando la conexión", "연결 확인 중"),
        ["No connection: you are offline, or a firewall blocks it"] = ("Sin conexión: no tienes internet o un cortafuegos la bloquea", "연결 안 됨: 오프라인이거나 방화벽이 막고 있습니다"),
        ["Couldn't make the zip ({0})."] = ("No se pudo crear el zip ({0}).", "zip을 만들 수 없습니다 ({0})."),
        ["No backups yet. The mod makes one when you meet another player."] = ("Aún no hay copias. El mod hace una cuando te encuentras con otro jugador.", "아직 백업이 없습니다. 다른 플레이어를 만나면 모드가 백업을 만듭니다."),
        ["Couldn't open {0} ({1})."] = ("No se pudo abrir {0} ({1}).", "{0}을(를) 열 수 없습니다 ({1})."),
    };
}
