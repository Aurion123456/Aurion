#include "localization.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <unordered_map>

namespace L10n {
namespace {

struct Entry {
    const wchar_t* en;
    const wchar_t* de;
    const wchar_t* es;
    const wchar_t* fr;
    const wchar_t* pt;
    const wchar_t* ja;
};



constexpr Entry kEntries[] = {

    { L"Home", L"Start", L"Inicio", L"Accueil", L"Início", L"ホーム" },
    { L"Editor", L"Editor", L"Editor", L"Éditeur", L"Editor", L"エディター" },
    { L"Hub", L"Hub", L"Hub", L"Hub", L"Hub", L"ハブ" },
    { L"Script Hub", L"Script-Hub", L"Hub de scripts", L"Hub de scripts", L"Hub de scripts", L"スクリプトハブ" },
    { L"Versions", L"Versionen", L"Versiones", L"Versions", L"Versões", L"バージョン" },
    { L"Accounts", L"Konten", L"Cuentas", L"Comptes", L"Contas", L"アカウント" },
    { L"Settings", L"Einstellungen", L"Ajustes", L"Paramètres", L"Configurações", L"設定" },
    { L"Scripts", L"Skripte", L"Scripts", L"Scripts", L"Scripts", L"スクリプト" },
    { L"Loader", L"Loader", L"Cargador", L"Chargeur", L"Carregador", L"ローダー" },
    { L"Run", L"Ausführen", L"Ejecutar", L"Exécuter", L"Executar", L"実行" },
    { L"Layout", L"Layout", L"Diseño", L"Disposition", L"Layout", L"レイアウト" },
    { L"Launch", L"Starten", L"Iniciar", L"Lancer", L"Iniciar", L"起動" },
    { L"Close Roblox", L"Roblox schließen", L"Cerrar Roblox", L"Fermer Roblox", L"Fechar Roblox", L"Robloxを閉じる" },
    { L"Download Roblox", L"Roblox herunterladen", L"Descargar Roblox", L"Télécharger Roblox", L"Baixar Roblox", L"Robloxをダウンロード" },
    { L"Delete Roblox", L"Roblox löschen", L"Eliminar Roblox", L"Supprimer Roblox", L"Excluir Roblox", L"Robloxを削除" },
    { L"Inject Module.dll", L"Module.dll injizieren", L"Inyectar Module.dll", L"Injecter Module.dll", L"Injetar Module.dll", L"Module.dllを注入" },
    { L"Search scripts", L"Skripte suchen", L"Buscar scripts", L"Rechercher des scripts", L"Pesquisar scripts", L"スクリプトを検索" },
    { L"Search settings", L"Einstellungen suchen", L"Buscar ajustes", L"Rechercher des paramètres", L"Pesquisar configurações", L"設定を検索" },
    { L"Search themes", L"Themes suchen", L"Buscar temas", L"Rechercher des thèmes", L"Pesquisar temas", L"テーマを検索" },
    { L"No scripts open", L"Keine Skripte geöffnet", L"No hay scripts abiertos", L"Aucun script ouvert", L"Nenhum script aberto", L"開いているスクリプトなし" },
    { L"No matches", L"Keine Treffer", L"Sin coincidencias", L"Aucun résultat", L"Nenhuma correspondência", L"一致なし" },
    { L"No client running", L"Kein Client läuft", L"Ningún cliente en ejecución", L"Aucun client en cours", L"Nenhum cliente em execução", L"実行中のクライアントなし" },
    { L"None registered", L"Keine registriert", L"Ninguna registrada", L"Aucune enregistrée", L"Nenhuma registrada", L"登録なし" },
    { L"Auto-execute primary", L"Primär automatisch ausführen", L"Auto-ejecutar principal", L"Exécuter le principal automatiquement", L"Autoexecutar principal", L"プライマリを自動実行" },
    { L"Execute on join", L"Beim Beitritt ausführen", L"Ejecutar al unirse", L"Exécuter à la connexion", L"Executar ao entrar", L"参加時に実行" },
    { L"Injected", L"Injiziert", L"Inyectado", L"Injecté", L"Injetado", L"注入済み" },
    { L"Ready", L"Bereit", L"Listo", L"Prêt", L"Pronto", L"準備完了" },
    { L"All", L"Alle", L"Todos", L"Tous", L"Todos", L"すべて" },
    { L"Ping", L"Ping", L"Ping", L"Ping", L"Ping", L"Ping" },
    { L"Refresh targets", L"Ziele aktualisieren", L"Actualizar objetivos", L"Actualiser les cibles", L"Atualizar alvos", L"ターゲットを更新" },
    { L"Selected only", L"Nur ausgewählte", L"Solo seleccionados", L"Sélection uniquement", L"Somente selecionados", L"選択のみ" },
    { L"All instances", L"Alle Instanzen", L"Todas las instancias", L"Toutes les instances", L"Todas as instâncias", L"すべてのインスタンス" },
    { L"No instance", L"Keine Instanz", L"Ninguna instancia", L"Aucune instance", L"Nenhuma instância", L"インスタンスなし" },
    { L"Targets: none online", L"Ziele: keine online", L"Objetivos: ninguno en línea", L"Cibles : aucune en ligne", L"Alvos: nenhum online", L"ターゲット: オンラインなし" },
    { L"No output yet. Inject Module.dll or run a script with Ctrl+Enter.", L"Noch keine Ausgabe. Module.dll injizieren oder Skript mit Strg+Enter ausführen.", L"Sin salida todavía. Inyecta Module.dll o ejecuta un script con Ctrl+Enter.", L"Aucune sortie pour l'instant. Injectez Module.dll ou exécutez un script avec Ctrl+Entrée.", L"Nenhuma saída ainda. Injete Module.dll ou execute um script com Ctrl+Enter.", L"出力はまだありません。Module.dllを注入するか、Ctrl+Enterでスクリプトを実行してください。" },
    { L"No output matches the filter.", L"Keine Ausgabe entspricht dem Filter.", L"Ninguna salida coincide con el filtro.", L"Aucune sortie ne correspond au filtre.", L"Nenhuma saída corresponde ao filtro.", L"フィルターに一致する出力がありません。" },
    { L"TERMINALS", L"TERMINALS", L"TERMINALES", L"TERMINAUX", L"TERMINAIS", L"ターミナル" },
    { L"SNIPPETS", L"SNIPPETS", L"FRAGMENTOS", L"EXTRAITS", L"TRECHOS", L"スニペット" },
    { L"EXECUTION TARGET", L"AUSFÜHRUNGSZIEL", L"OBJETIVO DE EJECUCIÓN", L"CIBLE D'EXÉCUTION", L"ALVO DE EXECUÇÃO", L"実行ターゲット" },
    { L"No active instances", L"Keine aktiven Instanzen", L"Sin instancias activas", L"Aucune instance active", L"Nenhuma instância ativa", L"アクティブなインスタンスなし" },
    { L"Inject into Roblox to register a target", L"In Roblox injizieren, um ein Ziel zu registrieren", L"Inyecta en Roblox para registrar un objetivo", L"Injectez dans Roblox pour enregistrer une cible", L"Injete no Roblox para registrar um alvo", L"Robloxに注入してターゲットを登録" },
    { L"Follow", L"Folgen", L"Seguir", L"Suivre", L"Seguir", L"追従" },
    { L"Filter", L"Filter", L"Filtro", L"Filtrer", L"Filtrar", L"フィルター" },


    { L"Cancel", L"Abbrechen", L"Cancelar", L"Annuler", L"Cancelar", L"キャンセル" },
    { L"Discard", L"Verwerfen", L"Descartar", L"Abandonner", L"Descartar", L"破棄" },
    { L"Save", L"Speichern", L"Guardar", L"Enregistrer", L"Salvar", L"保存" },
    { L"Copy", L"Kopieren", L"Copiar", L"Copier", L"Copiar", L"コピー" },
    { L"Copied", L"Kopiert", L"Copiado", L"Copié", L"Copiado", L"コピー済み" },
    { L"Later", L"Später", L"Más tarde", L"Plus tard", L"Depois", L"後で" },
    { L"Join the Discord", L"Discord beitreten", L"Unirse al Discord", L"Rejoindre le Discord", L"Entrar no Discord", L"Discordに参加" },
    { L"Join Discord", L"Discord beitreten", L"Unirse a Discord", L"Rejoindre Discord", L"Entrar no Discord", L"Discordに参加" },
    { L"Changelogs, support and early builds.", L"Changelogs, Support und frühe Builds.", L"Cambios, soporte y versiones anticipadas.", L"Notes de version, support et builds anticipés.", L"Changelogs, suporte e builds antecipados.", L"変更履歴、サポート、先行ビルド。" },
    { L"Unsaved changes", L"Ungespeicherte Änderungen", L"Cambios sin guardar", L"Modifications non enregistrées", L"Alterações não salvas", L"未保存の変更" },
    { L"Save As…", L"Speichern unter…", L"Guardar como…", L"Enregistrer sous…", L"Salvar como…", L"名前を付けて保存…" },
    { L"Close All Tabs", L"Alle Tabs schließen", L"Cerrar todas las pestañas", L"Fermer tous les onglets", L"Fechar todas as abas", L"すべてのタブを閉じる" },
    { L"Clear Output", L"Ausgabe leeren", L"Borrar salida", L"Effacer la sortie", L"Limpar saída", L"出力をクリア" },
    { L"Copy Output", L"Ausgabe kopieren", L"Copiar salida", L"Copier la sortie", L"Copiar saída", L"出力をコピー" },
    { L"Select All", L"Alles auswählen", L"Seleccionar todo", L"Tout sélectionner", L"Selecionar tudo", L"すべて選択" },
    { L"Activity Bar", L"Aktivitätsleiste", L"Barra de actividad", L"Barre d'activité", L"Barra de atividade", L"アクティビティバー" },
    { L"Explorer", L"Explorer", L"Explorador", L"Explorateur", L"Explorador", L"エクスプローラー" },
    { L"Status Bar", L"Statusleiste", L"Barra de estado", L"Barre d'état", L"Barra de status", L"ステータスバー" },
    { L"Full Screen", L"Vollbild", L"Pantalla completa", L"Plein écran", L"Tela cheia", L"全画面" },
    { L"Appearance", L"Darstellung", L"Apariencia", L"Apparence", L"Aparência", L"外観" },
    { L"Preferences reset to defaults.", L"Einstellungen auf Standard zurückgesetzt.", L"Preferencias restablecidas.", L"Préférences réinitialisées.", L"Preferências redefinidas.", L"設定を初期化しました。" },
    { L"Theme applied: ", L"Theme angewendet: ", L"Tema aplicado: ", L"Thème appliqué : ", L"Tema aplicado: ", L"テーマを適用: " },


    { L"General", L"Allgemein", L"General", L"Général", L"Geral", L"一般" },
    { L"Client", L"Client", L"Cliente", L"Client", L"Cliente", L"クライアント" },
    { L"Decompiler", L"Dekompiler", L"Descompilador", L"Décompilateur", L"Descompilador", L"逆コンパイラ" },
    { L"Custom CSS", L"Eigenes CSS", L"CSS personalizado", L"CSS personnalisé", L"CSS personalizado", L"カスタムCSS" },
    { L"MCP server", L"MCP-Server", L"Servidor MCP", L"Serveur MCP", L"Servidor MCP", L"MCPサーバー" },
    { L"Keybinds", L"Tastenkürzel", L"Atajos de teclado", L"Raccourcis clavier", L"Atalhos", L"キーバインド" },
    { L"Language", L"Sprache", L"Idioma", L"Langue", L"Idioma", L"言語" },
    { L"System", L"System", L"Sistema", L"Système", L"Sistema", L"システム" },
    { L"Files", L"Dateien", L"Archivos", L"Fichiers", L"Arquivos", L"ファイル" },
    { L"Account", L"Konto", L"Cuenta", L"Compte", L"Conta", L"アカウント" },
    { L"Core app behavior, startup, performance.", L"App-Verhalten, Start, Leistung.", L"Comportamiento, inicio y rendimiento.", L"Comportement de l'application, démarrage, performances.", L"Comportamento do app, inicialização, desempenho.", L"アプリの動作、起動、パフォーマンス。" },
    { L"Roblox client attachment and execution behavior.", L"Roblox-Client-Anbindung und Ausführungsverhalten.", L"Conexión al cliente Roblox y ejecución.", L"Attachement au client Roblox et exécution.", L"Conexão ao cliente Roblox e execução.", L"Robloxクライアントへの接続と実行。" },
    { L"Bytecode decompilation and pretty printing.", L"Bytecode-Dekompilierung und Formatierung.", L"Descompilación de bytecode y formato.", L"Décompilation de bytecode et mise en forme.", L"Descompilação de bytecode e formatação.", L"バイトコードの逆コンパイルと整形。" },
    { L"Script editor appearance and behavior.", L"Darstellung und Verhalten des Skript-Editors.", L"Apariencia y comportamiento del editor.", L"Apparence et comportement de l'éditeur de scripts.", L"Aparência e comportamento do editor.", L"スクリプトエディターの外観と動作。" },
    { L"Theme, colors, and visual settings.", L"Theme, Farben und visuelle Einstellungen.", L"Tema, colores y ajustes visuales.", L"Thème, couleurs et réglages visuels.", L"Tema, cores e ajustes visuais.", L"テーマ、色、表示設定。" },
    { L"Personalize the interface with your own stylesheet.", L"Oberfläche mit eigenem Stylesheet anpassen.", L"Personaliza la interfaz con tu hoja de estilo.", L"Personnalisez l'interface avec votre propre feuille de style.", L"Personalize a interface com sua folha de estilo.", L"独自のスタイルシートでUIをカスタマイズ。" },
    { L"Expose Aurion V1 tools to external MCP clients.", L"Aurion-V1-Werkzeuge für externe MCP-Clients bereitstellen.", L"Expone las herramientas de Aurion V1 a clientes MCP externos.", L"Expose les outils Aurion V1 aux clients MCP externes.", L"Expõe ferramentas do Aurion V1 para clientes MCP externos.", L"Aurion V1のツールを外部MCPクライアントに公開。" },
    { L"Keyboard shortcuts for common actions.", L"Tastenkürzel für häufige Aktionen.", L"Atajos de teclado para acciones comunes.", L"Raccourcis clavier pour les actions courantes.", L"Atalhos de teclado para ações comuns.", L"よく使う操作のキーボードショートカット。" },
    { L"Interface language and script dialect.", L"Oberflächensprache und Skript-Dialekt.", L"Idioma de la interfaz y dialecto de scripts.", L"Langue de l'interface et dialecte des scripts.", L"Idioma da interface e dialeto dos scripts.", L"UI言語とスクリプト方言。" },
    { L"Startup, updates, and background behavior.", L"Start, Updates und Hintergrundverhalten.", L"Inicio, actualizaciones y segundo plano.", L"Démarrage, mises à jour et arrière-plan.", L"Inicialização, atualizações e segundo plano.", L"起動、更新、バックグラウンド動作。" },
    { L"Workspace paths, saving, and session restore.", L"Arbeitsbereichspfade, Speichern und Sitzungswiederherstellung.", L"Rutas del espacio de trabajo, guardado y restauración.", L"Chemins de l'espace de travail, sauvegarde et restauration.", L"Caminhos do workspace, salvamento e restauração.", L"ワークスペースパス、保存、セッション復元。" },
    { L"License and Roblox account preferences.", L"Lizenz- und Roblox-Kontoeinstellungen.", L"Preferencias de licencia y cuenta Roblox.", L"Préférences de licence et de compte Roblox.", L"Preferências de licença e conta Roblox.", L"ライセンスとRobloxアカウントの設定。" },


    { L"Auto-execute primary script", L"Primärskript automatisch ausführen", L"Auto-ejecutar script principal", L"Exécuter le script principal automatiquement", L"Autoexecutar script principal", L"プライマリスクリプトを自動実行" },
    { L"Offer to run your primary script.", L"Anbieten, das Primärskript auszuführen.", L"Ofrecer ejecutar tu script principal.", L"Proposer d'exécuter votre script principal.", L"Oferecer executar seu script principal.", L"プライマリスクリプトの実行を提案。" },
    { L"Always on top", L"Immer im Vordergrund", L"Siempre encima", L"Toujours au premier plan", L"Sempre no topo", L"常に最前面" },
    { L"Keep Aurion V1 above other windows.", L"Aurion V1 über anderen Fenstern halten.", L"Mantener Aurion V1 sobre otras ventanas.", L"Garder Aurion V1 au-dessus des autres fenêtres.", L"Manter o Aurion V1 acima das outras janelas.", L"Aurion V1を他のウィンドウより前面に表示。" },
    { L"Capture privacy", L"Aufnahme-Datenschutz", L"Privacidad de captura", L"Confidentialité des captures", L"Privacidade de captura", L"キャプチャのプライバシー" },
    { L"Hide Aurion V1 in captures.", L"Aurion V1 in Aufnahmen ausblenden.", L"Ocultar Aurion V1 en capturas.", L"Masquer Aurion V1 dans les captures.", L"Ocultar o Aurion V1 em capturas.", L"キャプチャでAurion V1を隠す。" },
    { L"Discord Rich Presence", L"Discord Rich Presence", L"Discord Rich Presence", L"Discord Rich Presence", L"Discord Rich Presence", L"Discord Rich Presence" },
    { L"Auto-open console on output", L"Konsole bei Ausgabe automatisch öffnen", L"Abrir consola al mostrar salida", L"Ouvrir la console à la sortie", L"Abrir console ao mostrar saída", L"出力時にコンソールを自動で開く" },
    { L"Show console on new output.", L"Konsole bei neuer Ausgabe anzeigen.", L"Mostrar consola con nueva salida.", L"Afficher la console à chaque nouvelle sortie.", L"Mostrar console em nova saída.", L"新しい出力でコンソールを表示。" },
    { L"Max console lines", L"Max. Konsolenzeilen", L"Máx. líneas de consola", L"Lignes max. de la console", L"Máx. linhas do console", L"コンソール最大行数" },
    { L"Trim oldest lines when exceeded.", L"Älteste Zeilen bei Überschreitung entfernen.", L"Recortar las líneas más antiguas al superar el límite.", L"Supprimer les lignes les plus anciennes au-delà de la limite.", L"Remover as linhas mais antigas ao exceder o limite.", L"上限を超えたら古い行を削除。" },
    { L"Hardware acceleration", L"Hardwarebeschleunigung", L"Aceleración por hardware", L"Accélération matérielle", L"Aceleração por hardware", L"ハードウェアアクセラレーション" },
    { L"Use the GPU for rendering.", L"GPU zum Rendern verwenden.", L"Usar la GPU para renderizar.", L"Utiliser le GPU pour le rendu.", L"Usar a GPU para renderização.", L"描画にGPUを使用。" },
    { L"Unlock FPS", L"FPS entsperren", L"Desbloquear FPS", L"Débloquer les FPS", L"Desbloquear FPS", L"FPSを解除" },
    { L"FPS cap", L"FPS-Limit", L"Límite de FPS", L"Limite de FPS", L"Limite de FPS", L"FPS上限" },
    { L"Multi-instance", L"Mehrere Instanzen", L"Multiinstancia", L"Multi-instance", L"Multi-instância", L"マルチインスタンス" },
    { L"Allow multiple Roblox clients to run side by side.", L"Mehrere Roblox-Clients parallel zulassen.", L"Permitir varios clientes Roblox a la vez.", L"Autoriser plusieurs clients Roblox en parallèle.", L"Permitir vários clientes Roblox simultâneos.", L"複数のRobloxクライアントを同時に実行。" },
    { L"Auto-attach on launch", L"Beim Start automatisch anhängen", L"Auto-conectar al iniciar", L"Attachement auto au lancement", L"Autoanexar ao iniciar", L"起動時に自動接続" },
    { L"Inject Aurion V1 as soon as a Roblox client starts.", L"Aurion V1 injizieren, sobald ein Roblox-Client startet.", L"Inyectar Aurion V1 en cuanto se inicie un cliente Roblox.", L"Injecter Aurion V1 dès qu'un client Roblox démarre.", L"Injetar Aurion V1 assim que um cliente Roblox iniciar.", L"Robloxクライアント起動時にAurion V1を注入。" },
    { L"Run the primary script after a place finishes loading.", L"Primärskript ausführen, sobald ein Spiel geladen ist.", L"Ejecutar el script principal al terminar de cargar.", L"Exécuter le script principal une fois le jeu chargé.", L"Executar o script principal após o jogo carregar.", L"プレイス読み込み完了後にプライマリスクリプトを実行。" },
    { L"Block Roblox updates", L"Roblox-Updates blockieren", L"Bloquear actualizaciones de Roblox", L"Bloquer les mises à jour Roblox", L"Bloquear atualizações do Roblox", L"Robloxの更新をブロック" },
    { L"Keep the installed Roblox build from updating.", L"Verhindern, dass sich der installierte Roblox-Build aktualisiert.", L"Evitar que la versión instalada de Roblox se actualice.", L"Empêcher la version installée de Roblox de se mettre à jour.", L"Impedir que a versão instalada do Roblox atualize.", L"インストール済みRobloxの更新を防止。" },
    { L"Show attach notifications", L"Anhänge-Benachrichtigungen anzeigen", L"Mostrar notificaciones de conexión", L"Afficher les notifications d'attachement", L"Mostrar notificações de conexão", L"接続通知を表示" },
    { L"Display a toast when a client attaches or detaches.", L"Toast anzeigen, wenn ein Client verbindet oder trennt.", L"Mostrar aviso cuando un cliente se conecta o desconecta.", L"Afficher une notification quand un client s'attache ou se détache.", L"Mostrar aviso quando um cliente conecta ou desconecta.", L"クライアント接続・切断時に通知を表示。" },
    { L"Pretty print output", L"Ausgabe formatieren", L"Formatear salida", L"Formater la sortie", L"Formatar saída", L"出力を整形" },
    { L"Format decompiled Lua before showing it.", L"Dekompiliertes Lua vor Anzeige formatieren.", L"Formatear el Lua descompilado antes de mostrarlo.", L"Formater le Lua décompilé avant affichage.", L"Formatar o Lua descompilado antes de exibir.", L"逆コンパイルしたLuaを表示前に整形。" },
    { L"Include comments", L"Kommentare einbeziehen", L"Incluir comentarios", L"Inclure les commentaires", L"Incluir comentários", L"コメントを含める" },
    { L"Keep comments when the bytecode allows.", L"Kommentare behalten, wenn der Bytecode es erlaubt.", L"Conservar comentarios cuando el bytecode lo permita.", L"Conserver les commentaires lorsque le bytecode le permet.", L"Manter comentários quando o bytecode permitir.", L"バイトコードが許す限りコメントを保持。" },
    { L"Resolve service names", L"Dienstnamen auflösen", L"Resolver nombres de servicios", L"Résoudre les noms de services", L"Resolver nomes de serviços", L"サービス名を解決" },
    { L"Map common globals to readable service names.", L"Häufige Globals auf lesbare Dienstnamen abbilden.", L"Asignar nombres legibles a globales comunes.", L"Mapper les globales courants vers des noms de services lisibles.", L"Mapear globais comuns para nomes de serviços legíveis.", L"一般的なグローバルを読みやすいサービス名に対応付け。" },
    { L"Decompile depth", L"Dekompilierungstiefe", L"Profundidad de descompilación", L"Profondeur de décompilation", L"Profundidade de descompilação", L"逆コンパイル深度" },
    { L"Cache decompiled scripts", L"Dekompilierte Skripte zwischenspeichern", L"Almacenar scripts descompilados", L"Mettre en cache les scripts décompilés", L"Armazenar scripts descompilados em cache", L"逆コンパイル済みスクリプトをキャッシュ" },


    { L"Show script explorer", L"Skript-Explorer anzeigen", L"Mostrar explorador de scripts", L"Afficher l'explorateur de scripts", L"Mostrar explorador de scripts", L"スクリプトエクスプローラーを表示" },
    { L"Display the file explorer sidebar.", L"Datei-Explorer-Seitenleiste anzeigen.", L"Mostrar la barra lateral del explorador.", L"Afficher la barre latérale de l'explorateur.", L"Mostrar a barra lateral do explorador.", L"ファイルエクスプローラーのサイドバーを表示。" },
    { L"Show Library folder", L"Bibliotheksordner anzeigen", L"Mostrar carpeta Library", L"Afficher le dossier Library", L"Mostrar pasta Library", L"ライブラリフォルダーを表示" },
    { L"List bundled library scripts in the explorer.", L"Mitgelieferte Bibliotheksskripte im Explorer auflisten.", L"Listar los scripts de biblioteca incluidos.", L"Lister les scripts de bibliothèque fournis dans l'explorateur.", L"Listar os scripts de biblioteca incluídos no explorador.", L"同梱のライブラリスクリプトを一覧表示。" },
    { L"Show Scripts folder", L"Skripte-Ordner anzeigen", L"Mostrar carpeta Scripts", L"Afficher le dossier Scripts", L"Mostrar pasta Scripts", L"スクリプトフォルダーを表示" },
    { L"List saved scripts in the explorer.", L"Gespeicherte Skripte im Explorer auflisten.", L"Listar scripts guardados en el explorador.", L"Lister les scripts enregistrés dans l'explorateur.", L"Listar scripts salvos no explorador.", L"保存済みスクリプトを一覧表示。" },
    { L"Show Workspace folder", L"Workspace-Ordner anzeigen", L"Mostrar carpeta Workspace", L"Afficher le dossier Workspace", L"Mostrar pasta Workspace", L"ワークスペースフォルダーを表示" },
    { L"List the active workspace in the explorer.", L"Aktiven Arbeitsbereich im Explorer auflisten.", L"Listar el espacio de trabajo activo.", L"Lister l'espace de travail actif dans l'explorateur.", L"Listar o workspace ativo no explorador.", L"アクティブなワークスペースを一覧表示。" },
    { L"Show Auto Execute folder", L"Auto-Execute-Ordner anzeigen", L"Mostrar carpeta Auto Execute", L"Afficher le dossier Auto Execute", L"Mostrar pasta Auto Execute", L"自動実行フォルダーを表示" },
    { L"List scripts that run when a client attaches.", L"Skripte auflisten, die beim Anhängen laufen.", L"Listar scripts que se ejecutan al conectar.", L"Lister les scripts exécutés à l'attachement d'un client.", L"Listar scripts executados ao conectar um cliente.", L"接続時に実行されるスクリプトを一覧表示。" },
    { L"Font family", L"Schriftfamilie", L"Familia tipográfica", L"Famille de police", L"Família da fonte", L"フォントファミリー" },
    { L"Typeface used in the script editor.", L"Schriftart für den Skript-Editor.", L"Tipografía usada en el editor de scripts.", L"Police utilisée dans l'éditeur de scripts.", L"Fonte usada no editor de scripts.", L"スクリプトエディターで使用する書体。" },
    { L"Font size", L"Schriftgröße", L"Tamaño de fuente", L"Taille de police", L"Tamanho da fonte", L"フォントサイズ" },
    { L"Text size in the script editor.", L"Textgröße im Skript-Editor.", L"Tamaño del texto del editor.", L"Taille du texte dans l'éditeur de scripts.", L"Tamanho do texto no editor de scripts.", L"スクリプトエディターの文字サイズ。" },
    { L"Tab size", L"Tabulatorgröße", L"Tamaño de tabulación", L"Taille de tabulation", L"Tamanho da tabulação", L"タブ幅" },
    { L"Spaces inserted when pressing Tab.", L"Leerzeichen bei Tab.", L"Espacios insertados al pulsar Tab.", L"Espaces insérés en appuyant sur Tab.", L"Espaços inseridos ao pressionar Tab.", L"Tabキーで挿入するスペース数。" },
    { L"Font ligatures", L"Schriftligaturen", L"Ligaduras tipográficas", L"Ligatures de police", L"Ligaduras de fonte", L"フォントリガチャ" },
    { L"Render combined glyphs like => and !=.", L"Kombinierte Glyphen wie => und != darstellen.", L"Renderizar glifos combinados como => y !=.", L"Afficher les glyphes combinés comme => et !=.", L"Renderizar glifos combinados como => e !=.", L"=> や != などの合字を描画。" },


    { L"Enable custom CSS", L"Eigenes CSS aktivieren", L"Activar CSS personalizado", L"Activer le CSS personnalisé", L"Ativar CSS personalizado", L"カスタムCSSを有効化" },
    { L"Load the stylesheet from the Aurion V1 folder on startup.", L"Stylesheet beim Start aus dem Aurion-V1-Ordner laden.", L"Cargar la hoja de estilo desde la carpeta de Aurion V1 al iniciar.", L"Charger la feuille de style du dossier Aurion V1 au démarrage.", L"Carregar a folha de estilo da pasta do Aurion V1 ao iniciar.", L"起動時にAurion V1フォルダーからスタイルシートを読み込み。" },
    { L"Reload on save", L"Beim Speichern neu laden", L"Recargar al guardar", L"Recharger à l'enregistrement", L"Recarregar ao salvar", L"保存時に再読み込み" },
    { L"Apply edits without restarting Aurion V1.", L"Änderungen ohne Neustart anwenden.", L"Aplicar cambios sin reiniciar Aurion V1.", L"Appliquer les modifications sans redémarrer Aurion V1.", L"Aplicar edições sem reiniciar o Aurion V1.", L"Aurion V1を再起動せずに変更を適用。" },
    { L"Allow remote imports", L"Remote-Importe erlauben", L"Permitir importaciones remotas", L"Autoriser les imports distants", L"Permitir importações remotas", L"リモートインポートを許可" },
    { L"Stylesheet path", L"Stylesheet-Pfad", L"Ruta de la hoja de estilo", L"Chemin de la feuille de style", L"Caminho da folha de estilo", L"スタイルシートのパス" },
    { L"Located inside the Aurion V1 root folder.", L"Im Aurion-V1-Stammordner.", L"Ubicada en la carpeta raíz de Aurion V1.", L"Situé dans le dossier racine d'Aurion V1.", L"Localizada na pasta raiz do Aurion V1.", L"Aurion V1のルートフォルダー内。" },
    { L"Enable MCP server", L"MCP-Server aktivieren", L"Activar servidor MCP", L"Activer le serveur MCP", L"Ativar servidor MCP", L"MCPサーバーを有効化" },
    { L"Let external tools query Aurion V1 over HTTP.", L"Externen Tools Abfragen an Aurion V1 per HTTP erlauben.", L"Permitir que herramientas externas consulten Aurion V1 por HTTP.", L"Permettre aux outils externes d'interroger Aurion V1 via HTTP.", L"Permitir que ferramentas externas consultem o Aurion V1 via HTTP.", L"外部ツールがHTTP経由でAurion V1を照会できるようにする。" },
    { L"Port", L"Port", L"Puerto", L"Port", L"Porta", L"ポート" },
    { L"Local port for the MCP endpoint.", L"Lokaler Port für den MCP-Endpunkt.", L"Puerto local para el endpoint MCP.", L"Port local du point de terminaison MCP.", L"Porta local para o endpoint MCP.", L"MCPエンドポイントのローカルポート。" },
    { L"Read-only mode", L"Schreibgeschützter Modus", L"Modo de solo lectura", L"Mode lecture seule", L"Modo somente leitura", L"読み取り専用モード" },
    { L"Expose inspection tools only; block execution.", L"Nur Inspektionswerkzeuge bereitstellen; Ausführung blockieren.", L"Exponer solo herramientas de inspección; bloquear ejecución.", L"Exposer uniquement les outils d'inspection ; bloquer l'exécution.", L"Expor apenas ferramentas de inspeção; bloquear execução.", L"検査ツールのみ公開し、実行をブロック。" },
    { L"Bind address", L"Bind-Adresse", L"Dirección de enlace", L"Adresse d'écoute", L"Endereço de vínculo", L"バインドアドレス" },
    { L"Network interface the server listens on.", L"Netzwerkschnittstelle, auf der der Server lauscht.", L"Interfaz de red en la que escucha el servidor.", L"Interface réseau sur laquelle le serveur écoute.", L"Interface de rede na qual o servidor escuta.", L"サーバーが待ち受けるネットワークインターフェース。" },
    { L"Run script", L"Skript ausführen", L"Ejecutar script", L"Exécuter le script", L"Executar script", L"スクリプトを実行" },
    { L"Execute the active editor tab.", L"Aktiven Editor-Tab ausführen.", L"Ejecutar la pestaña activa del editor.", L"Exécuter l'onglet actif de l'éditeur.", L"Executar a aba ativa do editor.", L"アクティブなエディタータブを実行。" },
    { L"Open file", L"Datei öffnen", L"Abrir archivo", L"Ouvrir un fichier", L"Abrir arquivo", L"ファイルを開く" },
    { L"Open a script from disk.", L"Skript von der Festplatte öffnen.", L"Abrir un script desde el disco.", L"Ouvrir un script depuis le disque.", L"Abrir um script do disco.", L"ディスクからスクリプトを開く。" },
    { L"Save file", L"Datei speichern", L"Guardar archivo", L"Enregistrer le fichier", L"Salvar arquivo", L"ファイルを保存" },
    { L"Write the active script to disk.", L"Aktives Skript speichern.", L"Guardar el script activo en disco.", L"Écrire le script actif sur le disque.", L"Gravar o script ativo no disco.", L"アクティブなスクリプトを保存。" },
    { L"Save as", L"Speichern unter", L"Guardar como", L"Enregistrer sous", L"Salvar como", L"名前を付けて保存" },
    { L"Write the active script to a new path.", L"Aktives Skript unter neuem Pfad speichern.", L"Guardar el script activo en una nueva ruta.", L"Écrire le script actif vers un nouveau chemin.", L"Gravar o script ativo em um novo caminho.", L"アクティブなスクリプトを新しいパスに保存。" },
    { L"Close tab", L"Tab schließen", L"Cerrar pestaña", L"Fermer l'onglet", L"Fechar aba", L"タブを閉じる" },
    { L"Close the active editor tab.", L"Aktiven Editor-Tab schließen.", L"Cerrar la pestaña activa.", L"Fermer l'onglet actif de l'éditeur.", L"Fechar a aba ativa do editor.", L"アクティブなエディタータブを閉じる。" },
    { L"Open settings", L"Einstellungen öffnen", L"Abrir ajustes", L"Ouvrir les paramètres", L"Abrir configurações", L"設定を開く" },
    { L"Jump straight to the Settings page.", L"Direkt zur Seite Einstellungen springen.", L"Ir directamente a la página de ajustes.", L"Aller directement à la page Paramètres.", L"Ir direto para a página Configurações.", L"設定ページへ直接移動。" },
    { L"Open Script Hub", L"Script-Hub öffnen", L"Abrir Hub de scripts", L"Ouvrir le Hub de scripts", L"Abrir Hub de scripts", L"スクリプトハブを開く" },
    { L"Browse community scripts.", L"Community-Skripte durchsuchen.", L"Explorar scripts de la comunidad.", L"Parcourir les scripts de la communauté.", L"Navegar por scripts da comunidade.", L"コミュニティスクリプトを閲覧。" },


    { L"Auto-detect language", L"Sprache automatisch erkennen", L"Detectar idioma automáticamente", L"Détecter automatiquement la langue", L"Detectar idioma automaticamente", L"言語を自動検出" },
    { L"Follow the Windows display language.", L"Der Windows-Anzeigesprache folgen.", L"Seguir el idioma de pantalla de Windows.", L"Suivre la langue d'affichage de Windows.", L"Seguir o idioma de exibição do Windows.", L"Windowsの表示言語に従う。" },
    { L"Interface language", L"Oberflächensprache", L"Idioma de la interfaz", L"Langue de l'interface", L"Idioma da interface", L"表示言語" },
    { L"Language used across the Aurion V1 UI.", L"Sprache der Aurion-V1-Oberfläche.", L"Idioma usado en la interfaz de Aurion V1.", L"Langue utilisée dans l'interface Aurion V1.", L"Idioma usado na interface do Aurion V1.", L"Aurion V1のUIで使用する言語。" },
    { L"Script dialect", L"Skript-Dialekt", L"Dialecto de script", L"Dialecte de script", L"Dialeto de script", L"スクリプト方言" },
    { L"Parser mode for the script editor.", L"Parsermodus für den Skript-Editor.", L"Modo de análisis del editor de scripts.", L"Mode d'analyse de l'éditeur de scripts.", L"Modo de análise do editor de scripts.", L"スクリプトエディターのパーサーモード。" },


    { L"Start with Windows", L"Mit Windows starten", L"Iniciar con Windows", L"Lancer avec Windows", L"Iniciar com o Windows", L"Windowsと同時に起動" },
    { L"Open Aurion V1 when you sign in.", L"Aurion V1 bei der Anmeldung öffnen.", L"Abrir Aurion V1 al iniciar sesión.", L"Ouvrir Aurion V1 à l'ouverture de session.", L"Abrir o Aurion V1 ao entrar.", L"サインイン時にAurion V1を開く。" },
    { L"Minimize to tray", L"In Taskleiste minimieren", L"Minimizar a la bandeja", L"Réduire dans la barre d'état", L"Minimizar para bandeja", L"トレイに最小化" },
    { L"Keep Aurion V1 running when the window is closed.", L"Aurion V1 beim Schließen weiterlaufen lassen.", L"Mantener Aurion V1 al cerrar la ventana.", L"Garder Aurion V1 actif à la fermeture de la fenêtre.", L"Manter o Aurion V1 em execução ao fechar a janela.", L"ウィンドウを閉じてもAurion V1を実行し続ける。" },
    { L"Check for updates", L"Nach Updates suchen", L"Buscar actualizaciones", L"Rechercher des mises à jour", L"Verificar atualizações", L"更新を確認" },
    { L"Look for new releases on startup.", L"Beim Start nach neuen Versionen suchen.", L"Buscar nuevas versiones al iniciar.", L"Rechercher les nouvelles versions au démarrage.", L"Procurar novas versões ao iniciar.", L"起動時に新しいリリースを確認。" },
    { L"Update channel", L"Update-Kanal", L"Canal de actualización", L"Canal de mise à jour", L"Canal de atualização", L"更新チャンネル" },
    { L"Which release channel to follow.", L"Welchem Release-Kanal gefolgt wird.", L"Canal de versiones a seguir.", L"Canal de version à suivre.", L"Canal de lançamento a seguir.", L"追従するリリースチャンネル。" },
    { L"Startup page", L"Startseite", L"Página de inicio", L"Page de démarrage", L"Página inicial", L"起動ページ" },
    { L"What to show when Aurion V1 opens.", L"Was beim Start von Aurion V1 angezeigt wird.", L"Qué mostrar al abrir Aurion V1.", L"Ce qui s'affiche à l'ouverture d'Aurion V1.", L"O que mostrar quando o Aurion V1 abre.", L"Aurion V1起動時に表示するページ。" },
    { L"Stable", L"Stabil", L"Estable", L"Stable", L"Estável", L"安定版" },
    { L"Beta", L"Beta", L"Beta", L"Bêta", L"Beta", L"ベータ" },
    { L"Nightly", L"Nightly", L"Nocturna", L"Nightly", L"Nightly", L"ナイトリー" },
    { L"Workspace folder", L"Arbeitsbereichsordner", L"Carpeta de espacio de trabajo", L"Dossier de l'espace de travail", L"Pasta do workspace", L"ワークスペースフォルダー" },
    { L"Root folder used for scripts and packages.", L"Stammordner für Skripte und Pakete.", L"Carpeta raíz para scripts y paquetes.", L"Dossier racine utilisé pour les scripts et packages.", L"Pasta raiz usada para scripts e pacotes.", L"スクリプトとパッケージに使うルートフォルダー。" },
    { L"Auto save", L"Automatisch speichern", L"Guardado automático", L"Sauvegarde automatique", L"Salvamento automático", L"自動保存" },
    { L"Write editor changes to disk after a pause.", L"Editoränderungen nach einer Pause speichern.", L"Guardar cambios del editor tras una pausa.", L"Écrire les modifications après une pause.", L"Gravar alterações do editor após uma pausa.", L"一時停止後にエディターの変更を保存。" },
    { L"Auto save delay", L"Verzögerung der automatischen Speicherung", L"Retraso del guardado automático", L"Délai de sauvegarde automatique", L"Atraso do salvamento automático", L"自動保存の遅延" },
    { L"Idle time before an auto save.", L"Leerlaufzeit vor einer automatischen Speicherung.", L"Tiempo de inactividad antes de guardar.", L"Temps d'inactivité avant une sauvegarde auto.", L"Tempo ocioso antes do salvamento automático.", L"自動保存までのアイドル時間。" },
    { L"Confirm before closing tabs", L"Vor dem Schließen von Tabs bestätigen", L"Confirmar antes de cerrar pestañas", L"Confirmer avant de fermer les onglets", L"Confirmar antes de fechar abas", L"タブを閉じる前に確認" },
    { L"Warn when closing a tab with unsaved changes.", L"Warnen beim Schließen eines ungespeicherten Tabs.", L"Avisar al cerrar una pestaña con cambios sin guardar.", L"Avertir lors de la fermeture d'un onglet non enregistré.", L"Avisar ao fechar uma aba com alterações não salvas.", L"未保存の変更があるタブを閉じるときに警告。" },
    { L"Restore tabs on launch", L"Tabs beim Start wiederherstellen", L"Restaurar pestañas al iniciar", L"Restaurer les onglets au lancement", L"Restaurar abas ao iniciar", L"起動時にタブを復元" },
    { L"Reopen scripts from the last session.", L"Skripte der letzten Sitzung wieder öffnen.", L"Reabrir scripts de la última sesión.", L"Rouvrir les scripts de la dernière session.", L"Reabrir scripts da última sessão.", L"前回のセッションのスクリプトを再表示。" },
    { L"Remember account", L"Konto merken", L"Recordar cuenta", L"Mémoriser le compte", L"Lembrar conta", L"アカウントを記憶" },
    { L"Keep the Roblox session between launches.", L"Roblox-Sitzung zwischen Starts erhalten.", L"Conservar la sesión de Roblox entre inicios.", L"Conserver la session Roblox entre les lancements.", L"Manter a sessão Roblox entre inicializações.", L"起動間でRobloxセッションを保持。" },
    { L"Sync license automatically", L"Lizenz automatisch synchronisieren", L"Sincronizar licencia automáticamente", L"Synchroniser la licence automatiquement", L"Sincronizar licença automaticamente", L"ライセンスを自動同期" },
    { L"Refresh the Aurion V1 license in the background.", L"Aurion-V1-Lizenz im Hintergrund aktualisieren.", L"Actualizar la licencia de Aurion V1 en segundo plano.", L"Actualiser la licence Aurion V1 en arrière-plan.", L"Atualizar a licença do Aurion V1 em segundo plano.", L"バックグラウンドでAurion V1ライセンスを更新。" },
    { L"Show account chip on Home", L"Konto-Chip auf Startseite anzeigen", L"Mostrar chip de cuenta en Inicio", L"Afficher la puce de compte sur Accueil", L"Mostrar chip da conta na Home", L"ホームにアカウントチップを表示" },
    { L"Display the ACCOUNT TIME card.", L"ACCOUNT-TIME-Karte anzeigen.", L"Mostrar la tarjeta ACCOUNT TIME.", L"Afficher la carte ACCOUNT TIME.", L"Mostrar o cartão ACCOUNT TIME.", L"ACCOUNT TIMEカードを表示。" },
    { L"Loader build", L"Loader-Build", L"Compilación del cargador", L"Version du chargeur", L"Compilação do carregador", L"ローダービルド" },


    { L"Themes", L"Themes", L"Temas", L"Thèmes", L"Temas", L"テーマ" },
    { L"Background", L"Hintergrund", L"Fondo", L"Arrière-plan", L"Fundo", L"背景" },
    { L"Effects", L"Effekte", L"Efectos", L"Effets", L"Efeitos", L"エフェクト" },
    { L"Music", L"Musik", L"Música", L"Musique", L"Música", L"音楽" },
    { L"New theme", L"Neues Theme", L"Nuevo tema", L"Nouveau thème", L"Novo tema", L"新しいテーマ" },
    { L"Paste code", L"Code einfügen", L"Pegar código", L"Coller le code", L"Colar código", L"コードを貼り付け" },
    { L"Import", L"Importieren", L"Importar", L"Importer", L"Importar", L"インポート" },
    { L"Animated", L"Animiert", L"Animado", L"Animé", L"Animado", L"アニメーション" },
    { L"Normal", L"Normal", L"Normal", L"Normal", L"Normal", L"通常" },
    { L"Content Creator", L"Content Creator", L"Creador de contenido", L"Créateur de contenu", L"Criador de conteúdo", L"コンテンツクリエイター" },
    { L"Misc", L"Sonstiges", L"Miscelánea", L"Divers", L"Diversos", L"その他" },
    { L"Custom", L"Benutzerdefiniert", L"Personalizado", L"Personnalisé", L"Personalizado", L"カスタム" },
    { L"NORMAL", L"NORMAL", L"NORMAL", L"NORMAL", L"NORMAL", L"通常" },
    { L"CONTENT CREATOR", L"CONTENT CREATOR", L"CREADOR DE CONTENIDO", L"CRÉATEUR DE CONTENU", L"CRIADOR DE CONTEÚDO", L"コンテンツクリエイター" },
    { L"MISC", L"SONSTIGES", L"MISCELÁNEA", L"DIVERS", L"DIVERSOS", L"その他" },
    { L"CUSTOM", L"BENUTZERDEFINIERT", L"PERSONALIZADO", L"PERSONNALISÉ", L"PERSONALIZADO", L"カスタム" },
    { L"Show background", L"Hintergrund anzeigen", L"Mostrar fondo", L"Afficher l'arrière-plan", L"Mostrar fundo", L"背景を表示" },
    { L"Paint the soft radial backdrop behind the interface.", L"Sanften radialen Hintergrund hinter der Oberfläche zeichnen.", L"Dibujar el fondo radial suave tras la interfaz.", L"Peindre l'arrière-plan radial doux derrière l'interface.", L"Pintar o fundo radial suave atrás da interface.", L"UIの背後に柔らかな放射背景を描画。" },
    { L"Animate background", L"Hintergrund animieren", L"Animar fondo", L"Animer l'arrière-plan", L"Animar fundo", L"背景をアニメーション" },
    { L"Slowly drift the light glows while Aurion V1 is focused.", L"Lichtschein langsam bewegen, während Aurion V1 aktiv ist.", L"Mover lentamente los brillos mientras Aurion V1 está enfocado.", L"Faire dériver lentement les lueurs quand Aurion V1 est actif.", L"Mover lentamente os brilhos enquanto o Aurion V1 está em foco.", L"Aurion V1のフォーカス中に光をゆっくり動かす。" },
    { L"Glow intensity", L"Leuchtstärke", L"Intensidad del brillo", L"Intensité de la lueur", L"Intensidade do brilho", L"グロー強度" },
    { L"Opacity of the radial light layers.", L"Deckkraft der radialen Lichtschichten.", L"Opacidad de las capas de luz radiales.", L"Opacité des couches de lumière radiales.", L"Opacidade das camadas de luz radiais.", L"放射光レイヤーの不透明度。" },
    { L"Logo watermark", L"Logo-Wasserzeichen", L"Marca de agua del logo", L"Filigrane du logo", L"Marca d'água do logo", L"ロゴ透かし" },
    { L"Blend the faint Aurion V1 mark into the backdrop.", L"Schwaches Aurion-V1-Zeichen in den Hintergrund einblenden.", L"Mezclar la marca tenue de Aurion V1 en el fondo.", L"Fondre la marque discrète Aurion V1 dans l'arrière-plan.", L"Misturar a marca suave do Aurion V1 no fundo.", L"薄いAurion V1マークを背景に合成。" },
    { L"Edge glow", L"Randleuchten", L"Brillo de borde", L"Lueur des bords", L"Brilho da borda", L"エッジグロー" },
    { L"Add a subtle rim light along the top of the window.", L"Dezentes Randlicht oben am Fenster hinzufügen.", L"Añadir una luz sutil en el borde superior.", L"Ajouter une légère lumière sur le bord supérieur.", L"Adicionar uma luz sutil na borda superior.", L"ウィンドウ上部に控えめな縁取り光を追加。" },
    { L"Vignette", L"Vignette", L"Viñeta", L"Vignette", L"Vinheta", L"ビネット" },
    { L"Darken the outer edges of the app for focus.", L"Äußere Ränder der App zur Fokussierung abdunkeln.", L"Oscurecer los bordes para enfocar.", L"Assombrir les bords de l'application pour la concentration.", L"Escurecer as bordas do app para foco.", L"集中しやすいよう外周を暗く。" },
    { L"Film grain", L"Filmkorn", L"Grano de película", L"Grain de film", L"Granulação de filme", L"フィルムグレイン" },
    { L"Overlay a very light monochrome noise texture.", L"Sehr leichte monochrome Rauschtextur überlagern.", L"Superponer una textura de ruido monocromo muy leve.", L"Superposer une très légère texture de bruit monochrome.", L"Sobrepor uma textura de ruído monocromático bem leve.", L"非常に軽いモノクロノイズを重ねる。" },
    { L"Glow size", L"Leuchtgröße", L"Tamaño del brillo", L"Taille de la lueur", L"Tamanho do brilho", L"グローサイズ" },
    { L"How far the haze spreads across the window.", L"Wie weit sich der Dunst über das Fenster ausbreitet.", L"Cuánto se extiende la bruma por la ventana.", L"Jusqu'où la brume s'étend dans la fenêtre.", L"Até onde a névoa se espalha pela janela.", L"ウィンドウ全体への光の広がり。" },
    { L"Background music", L"Hintergrundmusik", L"Música de fondo", L"Musique d'arrière-plan", L"Música de fundo", L"BGM" },
    { L"Play the selected Aurion V1 soundtrack on loop.", L"Ausgewählten Aurion-V1-Soundtrack in Schleife abspielen.", L"Reproducir en bucle la banda sonora de Aurion V1.", L"Lire la bande-son Aurion V1 en boucle.", L"Tocar a trilha do Aurion V1 em loop.", L"選択したAurion V1サウンドトラックをループ再生。" },
    { L"Volume", L"Lautstärke", L"Volumen", L"Volume", L"Volume", L"音量" },
    { L"Playback level for the background music.", L"Wiedergabepegel der Hintergrundmusik.", L"Nivel de reproducción de la música de fondo.", L"Niveau de lecture de la musique d'arrière-plan.", L"Nível de reprodução da música de fundo.", L"BGMの再生音量。" },
    { L"Mute when unfocused", L"Stumm bei Inaktivität", L"Silenciar sin foco", L"Muet quand inactif", L"Mudo quando sem foco", L"非フォーカス時にミュート" },
    { L"Pause the soundtrack while another window is active.", L"Soundtrack pausieren, während ein anderes Fenster aktiv ist.", L"Pausar la música mientras otra ventana está activa.", L"Mettre la musique en pause quand une autre fenêtre est active.", L"Pausar a trilha enquanto outra janela estiver ativa.", L"他のウィンドウがアクティブな間は音楽を一時停止。" },
    { L"Reset preferences", L"Einstellungen zurücksetzen", L"Restablecer preferencias", L"Réinitialiser les préférences", L"Redefinir preferências", L"設定をリセット" },
    { L"No settings on this page.", L"Keine Einstellungen auf dieser Seite.", L"No hay ajustes en esta página.", L"Aucun paramètre sur cette page.", L"Nenhuma configuração nesta página.", L"このページに設定はありません。" },
    { L"No custom themes yet. Use + New theme to create one.", L"Noch keine eigenen Themes. Mit + Neues Theme erstellen.", L"Aún no hay temas personalizados. Usa + Nuevo tema.", L"Aucun thème personnalisé. Utilisez + Nouveau thème.", L"Nenhum tema personalizado ainda. Use + Novo tema.", L"カスタムテーマはまだありません。+ 新しいテーマで作成。" },
    { L"No themes in this category.", L"Keine Themes in dieser Kategorie.", L"No hay temas en esta categoría.", L"Aucun thème dans cette catégorie.", L"Nenhum tema nesta categoria.", L"このカテゴリにテーマはありません。" },
    { L"No themes match your search.", L"Keine Themes entsprechen deiner Suche.", L"Ningún tema coincide con tu búsqueda.", L"Aucun thème ne correspond à votre recherche.", L"Nenhum tema corresponde à sua busca.", L"検索に一致するテーマがありません。" },


    { L"Featured", L"Empfohlen", L"Destacados", L"À la une", L"Destaques", L"注目" },
    { L"Verified", L"Verifiziert", L"Verificado", L"Vérifié", L"Verificado", L"認証済み" },
    { L"Key", L"Key", L"Clave", L"Clé", L"Chave", L"キー" },
    { L"Featured scripts", L"Empfohlene Skripte", L"Scripts destacados", L"Scripts à la une", L"Scripts em destaque", L"注目のスクリプト" },
    { L"Popular scripts from trusted sources", L"Beliebte Skripte aus vertrauenswürdigen Quellen", L"Scripts populares de fuentes confiables", L"Scripts populaires de sources fiables", L"Scripts populares de fontes confiáveis", L"信頼できるソースの人気スクリプト" },
    { L"Verified only", L"Nur verifizierte", L"Solo verificados", L"Vérifiés uniquement", L"Somente verificados", L"認証済みのみ" },
    { L"No key system", L"Kein Key-System", L"Sin sistema de claves", L"Sans système de clé", L"Sem sistema de chave", L"キー不要" },
    { L"Not patched", L"Nicht gepatcht", L"No parcheado", L"Non patché", L"Não corrigido", L"未パッチ" },
    { L"SORT BY", L"SORTIEREN", L"ORDENAR POR", L"TRIER PAR", L"ORDENAR POR", L"並び替え" },
    { L"Latest", L"Neueste", L"Recientes", L"Récents", L"Recentes", L"最新" },
    { L"Views", L"Aufrufe", L"Vistas", L"Vues", L"Visualizações", L"閲覧数" },
    { L"Likes", L"Likes", L"Me gusta", L"J'aime", L"Curtidas", L"いいね" },
    { L"Sources", L"Quellen", L"Fuentes", L"Sources", L"Fontes", L"ソース" },
    { L"SOURCES", L"QUELLEN", L"FUENTES", L"SOURCES", L"FONTES", L"ソース" },
    { L"FILTERS", L"FILTER", L"FILTROS", L"FILTRES", L"FILTROS", L"フィルター" },
    { L"SORT BY", L"SORTIEREN", L"ORDENAR POR", L"TRIER PAR", L"ORDENAR POR", L"並び替え" },
    { L"Launchers", L"Launcher", L"Lanzadores", L"Lanceurs", L"Iniciadores", L"ランチャー" },
    { L"Launcher clients", L"Launcher-Clients", L"Clientes lanzadores", L"Clients lanceurs", L"Clientes iniciadores", L"ランチャークライアント" },
    { L"All launchers", L"Alle Launcher", L"Todos los lanzadores", L"Tous les lanceurs", L"Todos os iniciadores", L"すべてのランチャー" },
    { L"All versions", L"Alle Versionen", L"Todas las versiones", L"Toutes les versions", L"Todas as versões", L"すべてのバージョン" },
    { L"Running builds", L"Laufende Builds", L"Compilaciones en ejecución", L"Versions en cours", L"Builds em execução", L"実行中のビルド" },
    { L"Idle builds", L"Inaktive Builds", L"Compilaciones inactivas", L"Versions inactives", L"Builds ociosos", L"停止中のビルド" },
    { L"SHOW ONLY", L"NUR ANZEIGEN", L"MOSTRAR SOLO", L"AFFICHER SEULEMENT", L"MOSTRAR APENAS", L"表示のみ" },
    { L"Running", L"Läuft", L"En ejecución", L"En cours", L"Em execução", L"実行中" },
    { L"ACTIONS", L"AKTIONEN", L"ACCIONES", L"ACTIONS", L"AÇÕES", L"操作" },
    { L"Refresh", L"Aktualisieren", L"Actualizar", L"Actualiser", L"Atualizar", L"更新" },
    { L"Kill Roblox", L"Roblox beenden", L"Cerrar Roblox", L"Tuer Roblox", L"Encerrar Roblox", L"Robloxを終了" },
    { L"LAUNCHERS", L"LAUNCHER", L"LANZADORES", L"LANCEURS", L"INICIADORES", L"ランチャー" },
    { L"No launcher clients here", L"Keine Launcher-Clients vorhanden", L"No hay clientes lanzadores", L"Aucun client lanceur ici", L"Nenhum cliente iniciador aqui", L"ランチャークライアントなし" },
    { L"Manage", L"Verwalten", L"Gestionar", L"Gérer", L"Gerenciar", L"管理" },
    { L"Get it", L"Holen", L"Obtener", L"Obtenir", L"Obter", L"取得" },
    { L"Install a Roblox version", L"Roblox-Version installieren", L"Instalar una versión de Roblox", L"Installer une version de Roblox", L"Instalar uma versão do Roblox", L"Robloxバージョンをインストール" },
    { L"Download", L"Herunterladen", L"Descargar", L"Télécharger", L"Baixar", L"ダウンロード" },
    { L"Presets:", L"Voreinstellungen:", L"Preajustes:", L"Préréglages :", L"Predefinições:", L"プリセット:" },
    { L"Recommended", L"Empfohlen", L"Recomendado", L"Recommandé", L"Recomendado", L"おすすめ" },
    { L"INSTALLED VERSIONS", L"INSTALLIERTE VERSIONEN", L"VERSIONES INSTALADAS", L"VERSIONS INSTALLÉES", L"VERSÕES INSTALADAS", L"インストール済みバージョン" },
    { L"No Roblox versions installed yet", L"Noch keine Roblox-Versionen installiert", L"Aún no hay versiones de Roblox instaladas", L"Aucune version de Roblox installée", L"Nenhuma versão do Roblox instalada ainda", L"Robloxバージョンはまだインストールされていません" },
    { L"Install a version above to continue.", L"Installiere oben eine Version, um fortzufahren.", L"Instala una versión arriba para continuar.", L"Installez une version ci-dessus pour continuer.", L"Instale uma versão acima para continuar.", L"続行するには上でバージョンをインストールしてください。" },
    { L"No versions match the current filters", L"Keine Versionen entsprechen den Filtern", L"Ninguna versión coincide con los filtros", L"Aucune version ne correspond aux filtres", L"Nenhuma versão corresponde aos filtros atuais", L"現在のフィルターに一致するバージョンはありません" },
    { L"Adjust the search box or sidebar filters.", L"Suchfeld oder Seitenleistenfilter anpassen.", L"Ajusta la búsqueda o los filtros laterales.", L"Ajustez la recherche ou les filtres latéraux.", L"Ajuste a busca ou os filtros laterais.", L"検索ボックスまたはサイドバーフィルターを調整してください。" },
    { L"Installed", L"Installiert", L"Instalado", L"Installé", L"Instalado", L"インストール済み" },
    { L"Roblox Accounts", L"Roblox-Konten", L"Cuentas de Roblox", L"Comptes Roblox", L"Contas Roblox", L"Robloxアカウント" },
    { L"Launch separate Roblox sessions from one place", L"Separate Roblox-Sitzungen an einem Ort starten", L"Inicia sesiones de Roblox separadas desde un solo lugar", L"Lancez des sessions Roblox séparées au même endroit", L"Inicie sessões separadas do Roblox em um só lugar", L"別々のRobloxセッションを一か所から起動" },
    { L"Add account", L"Konto hinzufügen", L"Añadir cuenta", L"Ajouter un compte", L"Adicionar conta", L"アカウントを追加" },
    { L"Recently used", L"Zuletzt verwendet", L"Usados recientemente", L"Récemment utilisés", L"Usados recentemente", L"最近使用" },
    { L"Last launched", L"Zuletzt gestartet", L"Último inicio", L"Dernier lancement", L"Último lançamento", L"最終起動" },
    { L"Attention", L"Achtung", L"Atención", L"Attention", L"Atenção", L"要確認" },
    { L"Search accounts", L"Konten suchen", L"Buscar cuentas", L"Rechercher des comptes", L"Pesquisar contas", L"アカウントを検索" },
    { L"No accounts added", L"Keine Konten hinzugefügt", L"No hay cuentas añadidas", L"Aucun compte ajouté", L"Nenhuma conta adicionada", L"アカウントが追加されていません" },
    { L"Separate session per account", L"Separate Sitzung pro Konto", L"Sesión separada por cuenta", L"Session séparée par compte", L"Sessão separada por conta", L"アカウントごとに別セッション" },
    { L"Stored only on this PC", L"Nur auf diesem PC gespeichert", L"Guardado solo en este PC", L"Stocké uniquement sur ce PC", L"Armazenado apenas neste PC", L"このPCにのみ保存" },
    { L"Side-by-side with Multi-instance", L"Parallel mit Multi-Instanz", L"En paralelo con Multi-instancia", L"Côte à côte avec Multi-instance", L"Lado a lado com Multi-instância", L"マルチインスタンスと並行" },
    { L"Total accounts", L"Konten gesamt", L"Cuentas en total", L"Comptes au total", L"Contas no total", L"アカウント総数" },
    { L"Account", L"Konto", L"Cuenta", L"Compte", L"Conta", L"アカウント" },
    { L"Status", L"Status", L"Estado", L"Statut", L"Status", L"ステータス" },
    { L"Actions", L"Aktionen", L"Acciones", L"Actions", L"Ações", L"操作" },
    { L"Use", L"Verwenden", L"Usar", L"Utiliser", L"Usar", L"使用" },
    { L"Active", L"Aktiv", L"Activa", L"Actif", L"Ativa", L"アクティブ" },
    { L"No Roblox client", L"Kein Roblox-Client", L"Ningún cliente Roblox", L"Aucun client Roblox", L"Nenhum cliente Roblox", L"Robloxクライアントなし" },
    { L"No registered instances", L"Keine registrierten Instanzen", L"Ninguna instancia registrada", L"Aucune instance enregistrée", L"Nenhuma instância registrada", L"登録済みインスタンスなし" },
    { L"New script", L"Neues Skript", L"Nuevo script", L"Nouveau script", L"Novo script", L"新しいスクリプト" },
    { L"RECENT", L"ZULETZT", L"RECIENTES", L"RÉCENTS", L"RECENTES", L"最近" },
    { L"Nothing opened yet.", L"Noch nichts geöffnet.", L"Nada abierto todavía.", L"Rien d'ouvert pour l'instant.", L"Nada aberto ainda.", L"まだ何も開かれていません。" },
    { L"Roblox script loader", L"Roblox-Skript-Loader", L"Cargador de scripts de Roblox", L"Chargeur de scripts Roblox", L"Carregador de scripts Roblox", L"Robloxスクリプトローダー" },
    { L"Elevated", L"Erhöht", L"Elevado", L"Élevé", L"Elevado", L"管理者権限" },
    { L"Standard", L"Standard", L"Estándar", L"Standard", L"Padrão", L"標準" },
    { L"Standard user", L"Standardbenutzer", L"Usuario estándar", L"Utilisateur standard", L"Usuário padrão", L"標準ユーザー" },
    { L"Auto-download", L"Auto-Download", L"Descarga automática", L"Téléchargement auto", L"Download automático", L"自動ダウンロード" },
    { L"Injected", L"Injiziert", L"Inyectado", L"Injecté", L"Injetado", L"注入済み" },
    { L"WARN", L"WARN", L"AVISO", L"AVERT.", L"AVISO", L"警告" },
    { L"INFO", L"INFO", L"INFO", L"INFO", L"INFO", L"情報" },
    { L"ERR", L"FEHLER", L"ERROR", L"ERREUR", L"ERRO", L"エラー" },
    { L"OK", L"OK", L"OK", L"OK", L"OK", L"OK" },
    { L"On", L"An", L"Sí", L"Activé", L"Ligado", L"オン" },
    { L"Off", L"Aus", L"No", L"Désactivé", L"Desligado", L"オフ" },
    { L"Apply", L"Anwenden", L"Aplicar", L"Appliquer", L"Aplicar", L"適用" },
    { L"Exclude", L"Ausschließen", L"Excluir", L"Exclure", L"Excluir", L"除外" },
    { L"Exclude Aurion from the anti-virus", L"Aurion vom Virenschutz ausschließen", L"Excluir Aurion del antivirus", L"Exclure Aurion de l'antivirus", L"Excluir o Aurion do antivírus", L"Aurionをウイルス対策から除外" },
    { L"Add the Aurion folder to Windows Defender exclusions (asks for administrator approval).", L"Aurion-Ordner zu den Windows Defender-Ausnahmen hinzufügen (Administratorzustimmung erforderlich).", L"Añadir la carpeta Aurion a las exclusiones de Windows Defender (requiere permisos de administrador).", L"Ajouter le dossier Aurion aux exclusions Windows Defender (demande les droits administrateur).", L"Adicionar a pasta Aurion às exclusões do Windows Defender (solicita aprovação de administrador).", L"AurionフォルダーをWindows Defenderの除外に追加します（管理者承認が必要）。" },
};

const std::unordered_map<std::wstring, std::array<const wchar_t*, kLanguageCount>>& Table() {
    static const auto table = [] {
        std::unordered_map<std::wstring, std::array<const wchar_t*, kLanguageCount>> map;
        for (const Entry& e : kEntries) {
            map.emplace(e.en, std::array<const wchar_t*, kLanguageCount>{ e.en, e.de, e.es, e.fr, e.pt, e.ja });
        }
        return map;
    }();
    return table;
}

std::atomic<int> g_language{ kEnglish };

}

void SetLanguage(int index) {
    if (index < 0 || index >= kLanguageCount) index = kEnglish;
    g_language.store(index, std::memory_order_relaxed);
}

int Language() {
    return g_language.load(std::memory_order_relaxed);
}

int DetectSystemLanguage() {
    const LANGID lang = GetUserDefaultUILanguage();
    const wchar_t* locale = nullptr;
    wchar_t buffer[LOCALE_NAME_MAX_LENGTH]{};
    if (GetUserDefaultLocaleName(buffer, LOCALE_NAME_MAX_LENGTH) > 0) locale = buffer;
    int index = kEnglish;
    if (lang == 0x0407 || (locale && wcsncmp(locale, L"de", 2) == 0)) index = kGerman;
    else if (lang == 0x040A || lang == 0x0C0A || (locale && wcsncmp(locale, L"es", 2) == 0)) index = kSpanish;
    else if (lang == 0x040C || lang == 0x0C0C || (locale && wcsncmp(locale, L"fr", 2) == 0)) index = kFrench;
    else if (lang == 0x0416 || lang == 0x0816 || (locale && wcsncmp(locale, L"pt", 2) == 0)) index = kPortuguese;
    else if (lang == 0x0411 || (locale && wcsncmp(locale, L"ja", 2) == 0)) index = kJapanese;
    return index;
}

std::wstring Translate(std::wstring_view text) {
    const int language = g_language.load(std::memory_order_relaxed);
    if (language == kEnglish || text.empty()) return std::wstring(text);
    const auto& map = Table();
    const auto it = map.find(std::wstring(text));
    if (it == map.end()) return std::wstring(text);
    const wchar_t* value = it->second[static_cast<size_t>(language)];
    return value ? std::wstring(value) : std::wstring(text);
}

}
