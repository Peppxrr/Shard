import { useEffect, useState } from "react";
import type { GameSessionInfo } from "../../shared/contracts";
import { Icon } from "./ui";

// Windows: input aimed at a game that runs as administrator never reaches the
// app's own hotkey hook. An elevated core (Recording priority) observes the
// hotkeys itself and covers such games, so the notice shows only without it.
export function ElevatedGameNotice() {
  const [game, setGame] = useState<string | null>(null);
  const [covered, setCovered] = useState(false);
  useEffect(() => {
    if (window.shard.platform !== "win32") return;
    let disposed = false;
    const refresh = () => void window.shard.invoke("game.sessions").then(raw => {
      if (disposed) return;
      const primary = (raw as GameSessionInfo[]).find(session => session.primary && session.elevated === true);
      setGame(primary ? primary.name || primary.exe : null);
    }).catch(() => {});
    refresh();
    const offCore = window.shard.onCoreEvent(type => {
      if (type === "ready" || type === "game.changed" || type === "game.session") refresh();
    });
    void window.shard.getRecordingPriority().then(status => { if (!disposed) setCovered(status.coreElevated); }).catch(() => {});
    const offPriority = window.shard.onRecordingPriority(status => setCovered(status.coreElevated));
    return () => { disposed = true; offCore(); offPriority(); };
  }, []);
  if (!game || covered) return null;
  return <div data-shard-component="hotkeys-elevated-notice" role="status" className="editor-notice">
    <Icon name="key" size={15} />
    <span><strong>{game}</strong> runs as administrator, so your shortcuts can’t reach it while it has focus. Turn on <strong>Recording priority</strong> in Settings › App to fix this.</span>
  </div>;
}
