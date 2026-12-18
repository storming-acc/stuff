import {
  useEffect,
  useRef,
  useState,
  type CSSProperties,
  type ReactNode,
} from "react";
import {
  LOVED_PROFILE_URL,
  LOVED_USER,
  PROFILE_URL,
  SERVER_INVITE,
  USER,
  account,
  createdLong,
  createdShort,
  formatAge,
  lovedAccount,
  lovedCreatedLong,
  profileSummary,
} from "./profile";

const FLY_AWAY = {
  videoId: "cMg8KaMdDYo",
  title: "Fly Away",
  artist: "TheFatRat feat. Anjulie",
};

const LOVE_SONG = {
  videoId: "GxldQ9eX2wo",
  title: "Until I Found You",
  artist: "Stephen Sanchez",
};

type IconName =
  | "arrow"
  | "arrowDown"
  | "check"
  | "close"
  | "copy"
  | "download"
  | "link"
  | "menu"
  | "reset"
  | "heart"
  | "play"
  | "pause"
  | "music";

function Icon({ name, size = 18 }: { name: IconName; size?: number }) {
  const paths: Record<IconName, ReactNode> = {
    arrow: <><path d="M7 17 17 7" /><path d="M7 7h10v10" /></>,
    arrowDown: <><path d="M12 4v16" /><path d="m6 14 6 6 6-6" /></>,
    check: <path d="m5 12 4 4L19 6" />,
    close: <><path d="m6 6 12 12" /><path d="m18 6-12 12" /></>,
    copy: <><rect x="8" y="8" width="12" height="12" rx="2" /><path d="M16 8V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v8a2 2 0 0 0 2 2h2" /></>,
    download: <><path d="M12 3v12" /><path d="m7 10 5 5 5-5" /><path d="M5 21h14" /></>,
    link: <><path d="M10 13a5 5 0 0 0 7.1.1l2-2a5 5 0 0 0-7.1-7.1l-1.1 1.1" /><path d="M14 11a5 5 0 0 0-7.1-.1l-2 2A5 5 0 0 0 12 20l1.1-1.1" /></>,
    menu: <><path d="M4 8h16" /><path d="M4 16h16" /></>,
    reset: <><path d="M3 12a9 9 0 1 0 3-6.7L3 8" /><path d="M3 3v5h5" /></>,
    heart: <path d="M20.8 4.6a5.5 5.5 0 0 0-7.8 0L12 5.7l-1.1-1.1a5.5 5.5 0 0 0-7.8 7.8l1.1 1.1L12 21l7.8-7.5 1.1-1.1a5.5 5.5 0 0 0-.1-7.8Z" />,
    play: <path d="m8 5 11 7-11 7Z" />,
    pause: <><path d="M9 5v14" /><path d="M15 5v14" /></>,
    music: <><path d="M9 18V5l11-2v13" /><circle cx="6" cy="18" r="3" /><circle cx="17" cy="16" r="3" /></>,
  };

  return (
    <svg
      aria-hidden="true"
      width={size}
      height={size}
      viewBox="0 0 24 24"
      fill="none"
      stroke="currentColor"
      strokeWidth="1.8"
      strokeLinecap="round"
      strokeLinejoin="round"
    >
      {paths[name]}
    </svg>
  );
}

function Avatar({
  className = "",
  style,
  eager = false,
  src = USER.avatar,
  alt = "storm_tuff's profile avatar",
  initials = "ST",
}: {
  className?: string;
  style?: CSSProperties;
  eager?: boolean;
  src?: string;
  alt?: string;
  initials?: string;
}) {
  const [failed, setFailed] = useState(false);

  if (failed) {
    return (
      <div className={`avatar-fallback ${className}`} style={style} role="img" aria-label={`${initials} monogram`}>
        {initials}
      </div>
    );
  }

  return (
    <img
      className={className}
      style={style}
      src={src}
      alt={alt}
      draggable="false"
      loading={eager ? "eager" : "lazy"}
      fetchPriority={eager ? "high" : "auto"}
      onError={() => setFailed(true)}
    />
  );
}

function Reveal({
  children,
  className = "",
  delay = 0,
}: {
  children: ReactNode;
  className?: string;
  delay?: number;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const [visible, setVisible] = useState(false);

  useEffect(() => {
    const node = ref.current;
    if (!node) return;
    if (window.matchMedia("(prefers-reduced-motion: reduce)").matches) {
      setVisible(true);
      return;
    }
    const observer = new IntersectionObserver(
      ([entry]) => {
        if (entry.isIntersecting) {
          setVisible(true);
          observer.disconnect();
        }
      },
      { threshold: 0.12, rootMargin: "0px 0px -6%" },
    );
    observer.observe(node);
    return () => observer.disconnect();
  }, []);

  return (
    <div
      ref={ref}
      className={`reveal ${visible ? "is-visible" : ""} ${className}`}
      style={{ "--reveal-delay": `${delay}ms` } as CSSProperties}
    >
      {children}
    </div>
  );
}

function useScrollVariable(mode: "hero" | "scene") {
  const ref = useRef<HTMLElement>(null);

  useEffect(() => {
    const node = ref.current;
    if (!node) return;
    const reduced = window.matchMedia("(prefers-reduced-motion: reduce)").matches;
    if (reduced) {
      node.style.setProperty(mode === "hero" ? "--hero-p" : "--scene-p", mode === "hero" ? "0" : "0.72");
      return;
    }

    let frame = 0;
    const update = () => {
      frame = 0;
      const rect = node.getBoundingClientRect();
      const progress = mode === "hero"
        ? Math.min(1, Math.max(0, window.scrollY / Math.max(window.innerHeight, 1)))
        : Math.min(1, Math.max(0, -rect.top / Math.max(rect.height - window.innerHeight, 1)));
      node.style.setProperty(mode === "hero" ? "--hero-p" : "--scene-p", progress.toFixed(4));
    };
    const requestUpdate = () => {
      if (!frame) frame = window.requestAnimationFrame(update);
    };
    update();
    window.addEventListener("scroll", requestUpdate, { passive: true });
    window.addEventListener("resize", requestUpdate);
    return () => {
      window.removeEventListener("scroll", requestUpdate);
      window.removeEventListener("resize", requestUpdate);
      if (frame) window.cancelAnimationFrame(frame);
    };
  }, [mode]);

  return ref;
}

function CopyButton({
  label,
  copied,
  onClick,
  className = "",
}: {
  label: string;
  copied: boolean;
  onClick: () => void;
  className?: string;
}) {
  return (
    <button className={`copy-button ${copied ? "is-copied" : ""} ${className}`} onClick={onClick} type="button">
      <span>{copied ? "Copied" : label}</span>
      <Icon name={copied ? "check" : "copy"} size={16} />
    </button>
  );
}

const navItems = [
  { id: "overview", label: "Overview" },
  { id: "details", label: "Details" },
  { id: "avatar", label: "Avatar" },
  { id: "music", label: "Music" },
  { id: "love", label: "My person" },
  { id: "connect", label: "Save" },
];

const floatingHearts = Array.from({ length: 20 }, (_, index) => ({
  left: (index * 43 + 7) % 100,
  size: 14 + (index % 5) * 8,
  delay: -((index * 1.37) % 11),
  duration: 9 + (index % 6) * 1.4,
  drift: ((index % 5) - 2) * 24,
}));

export default function App() {
  const [menuOpen, setMenuOpen] = useState(false);
  const [scrolled, setScrolled] = useState(false);
  const [activeSection, setActiveSection] = useState("overview");
  const [loveActive, setLoveActive] = useState(false);
  const [copied, setCopied] = useState<string | null>(null);
  const [toast, setToast] = useState<string | null>(null);
  const [decoderOpen, setDecoderOpen] = useState(false);
  const [shape, setShape] = useState<"circle" | "rounded" | "square">("circle");
  const [backdrop, setBackdrop] = useState<"lime" | "paper" | "ink" | "coral">("lime");
  const [zoom, setZoom] = useState(100);
  const [playing, setPlaying] = useState(false);
  const [volume, setVolume] = useState(0.65);
  const [musicPlayerReady, setMusicPlayerReady] = useState(false);
  const [gateVisible, setGateVisible] = useState(true);
  const [gateLeaving, setGateLeaving] = useState(false);
  const musicFrameRef = useRef<HTMLIFrameElement>(null);
  const activeVideoRef = useRef(FLY_AWAY.videoId);
  const trackTimesRef = useRef<Record<string, number>>({
    [FLY_AWAY.videoId]: 0,
    [LOVE_SONG.videoId]: 0,
  });
  const playingRef = useRef(false);
  const volumeRef = useRef(0.65);
  const startRequestedRef = useRef(false);
  const gateTimerRef = useRef<number | null>(null);
  const musicTransitionTimersRef = useRef<number[]>([]);
  const currentSong = loveActive ? LOVE_SONG : FLY_AWAY;
  const toastTimer = useRef<number | null>(null);
  const copyTimer = useRef<number | null>(null);
  const progressRef = useRef<HTMLDivElement>(null);
  const heroRef = useScrollVariable("hero");
  const sceneRef = useScrollVariable("scene");
  const loveSectionRef = useRef<HTMLElement>(null);
  const sendMusicCommand = (func: string, args: unknown[] = []) => {
    musicFrameRef.current?.contentWindow?.postMessage(
      JSON.stringify({ event: "command", func, args }),
      "https://www.youtube-nocookie.com",
    );
  };

  const clearMusicTransition = () => {
    musicTransitionTimersRef.current.forEach((timer) => window.clearTimeout(timer));
    musicTransitionTimersRef.current = [];
  };

  const scheduleMusicTransition = (callback: () => void, delay: number) => {
    const timer = window.setTimeout(callback, delay);
    musicTransitionTimersRef.current.push(timer);
  };

  const startMusic = () => {
    startRequestedRef.current = false;
    sendMusicCommand("setVolume", [Math.round(volumeRef.current * 100)]);
    if (volumeRef.current > 0) sendMusicCommand("unMute");
    else sendMusicCommand("mute");
    sendMusicCommand("playVideo");
    playingRef.current = true;
    setPlaying(true);
  };

  const enterSite = () => {
    if (gateLeaving) return;
    window.scrollTo(0, 0);
    startRequestedRef.current = true;
    if (musicPlayerReady) startMusic();
    setGateLeaving(true);
    gateTimerRef.current = window.setTimeout(() => setGateVisible(false), 800);
  };

  const toggleMusic = () => {
    clearMusicTransition();
    const nextPlaying = !playingRef.current;
    sendMusicCommand("setVolume", [Math.round(volumeRef.current * 100)]);
    if (volumeRef.current > 0) sendMusicCommand("unMute");
    else sendMusicCommand("mute");
    sendMusicCommand(nextPlaying ? "playVideo" : "pauseVideo");
    playingRef.current = nextPlaying;
    setPlaying(nextPlaying);
  };

  const changeMusicVolume = (nextVolume: number) => {
    clearMusicTransition();
    volumeRef.current = nextVolume;
    setVolume(nextVolume);
    sendMusicCommand("setVolume", [Math.round(nextVolume * 100)]);
    if (nextVolume > 0) sendMusicCommand("unMute");
    else sendMusicCommand("mute");
  };

  const onMusicPlayerLoad = () => {
    sendMusicCommand("addEventListener", ["onStateChange"]);
    sendMusicCommand("setVolume", [Math.round(volumeRef.current * 100)]);
    setMusicPlayerReady(true);
    if (startRequestedRef.current) startMusic();
  };

  useEffect(() => {
    if (!musicPlayerReady || activeVideoRef.current === currentSong.videoId) return;
    clearMusicTransition();
    const nextVideoId = currentSong.videoId;
    const resumeAt = trackTimesRef.current[nextVideoId] ?? 0;

    if (!playingRef.current) {
      activeVideoRef.current = nextVideoId;
      sendMusicCommand("cueVideoById", [nextVideoId, resumeAt]);
      return;
    }

    const steps = 12;
    const fadeOut = (step: number) => {
      sendMusicCommand("setVolume", [Math.round(volumeRef.current * (1 - step / steps) * 100)]);
      if (step < steps) {
        scheduleMusicTransition(() => fadeOut(step + 1), 50);
        return;
      }

      activeVideoRef.current = nextVideoId;
      sendMusicCommand("loadVideoById", [nextVideoId, resumeAt]);
      const fadeIn = (fadeStep: number) => {
        sendMusicCommand("setVolume", [Math.round(volumeRef.current * (fadeStep / steps) * 100)]);
        if (fadeStep < steps) {
          scheduleMusicTransition(() => fadeIn(fadeStep + 1), 65);
        } else if (volumeRef.current > 0) {
          sendMusicCommand("unMute");
        }
      };
      scheduleMusicTransition(() => fadeIn(1), 180);
    };

    fadeOut(1);
  }, [currentSong, musicPlayerReady]);

  useEffect(() => {
    if (!musicPlayerReady || !playing) return;
    const timer = window.setInterval(() => sendMusicCommand("getCurrentTime"), 750);
    return () => window.clearInterval(timer);
  }, [musicPlayerReady, playing]);

  useEffect(() => {
    if (!gateVisible) return;
    const previousOverflow = document.body.style.overflow;
    document.body.style.overflow = "hidden";
    return () => {
      document.body.style.overflow = previousOverflow;
    };
  }, [gateVisible]);

  useEffect(() => () => {
    clearMusicTransition();
    if (gateTimerRef.current) window.clearTimeout(gateTimerRef.current);
  }, []);

  useEffect(() => {
    const onPlayerMessage = (event: MessageEvent) => {
      if (event.origin !== "https://www.youtube-nocookie.com" && event.origin !== "https://www.youtube.com") return;
      if (typeof event.data !== "string") return;
      try {
        const message = JSON.parse(event.data) as {
          event?: string;
          info?: number | { playerState?: number; currentTime?: number };
          infoDelivery?: { playerState?: number; currentTime?: number };
        };
        const details = message.infoDelivery
          ?? (typeof message.info === "object" ? message.info : undefined);
        if (typeof details?.currentTime === "number") {
          trackTimesRef.current[activeVideoRef.current] = details.currentTime;
        }
        const state = message.event === "infoDelivery"
          ? details?.playerState
          : typeof message.info === "number" ? message.info : details?.playerState;
        if ((message.event === "onStateChange" || message.event === "infoDelivery") && typeof state === "number") {
          const isPlaying = state === 1 || state === 3;
          playingRef.current = isPlaying;
          setPlaying(isPlaying);
        }
      } catch {
        // Ignore non-JSON messages sent by the embedded player.
      }
    };
    window.addEventListener("message", onPlayerMessage);
    return () => window.removeEventListener("message", onPlayerMessage);
  }, []);

  const notify = (message: string) => {
    setToast(message);
    if (toastTimer.current) window.clearTimeout(toastTimer.current);
    toastTimer.current = window.setTimeout(() => setToast(null), 2600);
  };

  const copyText = async (key: string, value: string, label: string) => {
    let success = false;
    try {
      await navigator.clipboard.writeText(value);
      success = true;
    } catch {
      const textArea = document.createElement("textarea");
      try {
        textArea.value = value;
        textArea.style.position = "fixed";
        textArea.style.opacity = "0";
        document.body.appendChild(textArea);
        textArea.select();
        success = document.execCommand("copy");
      } catch {
        success = false;
      } finally {
        textArea.remove();
      }
    }

    if (success) {
      setCopied(key);
      notify(`${label} copied to clipboard`);
      if (copyTimer.current) window.clearTimeout(copyTimer.current);
      copyTimer.current = window.setTimeout(() => setCopied(null), 1800);
    } else {
      notify("Copy was blocked by your browser");
    }
  };

  useEffect(() => {
    let frame = 0;
    const update = () => {
      frame = 0;
      setScrolled(window.scrollY > 24);
      const max = document.documentElement.scrollHeight - window.innerHeight;
      const progress = max > 0 ? window.scrollY / max : 0;
      if (progressRef.current) progressRef.current.style.transform = `scaleX(${progress})`;
    };
    const onScroll = () => {
      if (!frame) frame = window.requestAnimationFrame(update);
    };
    update();
    window.addEventListener("scroll", onScroll, { passive: true });
    window.addEventListener("resize", onScroll);
    return () => {
      window.removeEventListener("scroll", onScroll);
      window.removeEventListener("resize", onScroll);
      if (frame) window.cancelAnimationFrame(frame);
    };
  }, []);

  useEffect(() => {
    const sections = navItems
      .map((item) => document.getElementById(item.id))
      .filter((section): section is HTMLElement => Boolean(section));
    const observer = new IntersectionObserver(
      (entries) => {
        const visible = entries
          .filter((entry) => entry.isIntersecting)
          .sort((a, b) => b.intersectionRatio - a.intersectionRatio)[0];
        if (visible) setActiveSection(visible.target.id);
      },
      { rootMargin: "-25% 0px -55%", threshold: [0, 0.1, 0.4] },
    );
    sections.forEach((section) => observer.observe(section));
    return () => observer.disconnect();
  }, []);

  useEffect(() => {
    let frame = 0;
    const update = () => {
      frame = 0;
      const section = loveSectionRef.current;
      if (!section) return;
      const rect = section.getBoundingClientRect();
      const active = rect.top <= window.innerHeight * 0.58 && rect.bottom >= window.innerHeight * 0.38;
      setLoveActive(active);
    };
    const onScroll = () => {
      if (!frame) frame = window.requestAnimationFrame(update);
    };
    update();
    window.addEventListener("scroll", onScroll, { passive: true });
    window.addEventListener("resize", onScroll);
    return () => {
      window.removeEventListener("scroll", onScroll);
      window.removeEventListener("resize", onScroll);
      if (frame) window.cancelAnimationFrame(frame);
    };
  }, []);

  useEffect(() => {
    document.body.style.overflow = menuOpen ? "hidden" : "";
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") setMenuOpen(false);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => {
      document.body.style.overflow = "";
      window.removeEventListener("keydown", onKeyDown);
    };
  }, [menuOpen]);

  useEffect(() => () => {
    if (toastTimer.current) window.clearTimeout(toastTimer.current);
    if (copyTimer.current) window.clearTimeout(copyTimer.current);
  }, []);

  const saveContact = () => {
    const vcard = [
      "BEGIN:VCARD",
      "VERSION:3.0",
      "FN:storm_tuff",
      "NICKNAME:storm_tuff",
      `URL:${PROFILE_URL}`,
      `PHOTO;VALUE=URI:${USER.avatar}`,
      `NOTE:Discord user ID: ${USER.id}. Account created: ${createdLong}.`,
      "END:VCARD",
    ].join("\r\n");
    const url = URL.createObjectURL(new Blob([vcard], { type: "text/vcard;charset=utf-8" }));
    const link = document.createElement("a");
    link.href = url;
    link.download = "storm_tuff.vcf";
    document.body.appendChild(link);
    link.click();
    link.remove();
    window.setTimeout(() => URL.revokeObjectURL(url), 1000);
    notify("Contact card downloaded");
  };

  const resetPreview = () => {
    setShape("circle");
    setBackdrop("lime");
    setZoom(100);
  };

  return (
    <div className="site-shell">
      {gateVisible && (
        <div className={`music-gate ${gateLeaving ? "is-leaving" : ""}`} role="dialog" aria-modal="true" aria-label="Start the music and enter the page">
          <div className="music-gate-content">
            <span className="music-gate-kicker">A LITTLE SONG FOR YOU</span>
            <h1>Come fly away.</h1>
            <p>TheFatRat · Fly Away</p>
            <button type="button" onClick={enterSite} autoFocus>
              <Icon name="play" size={18} /> Enter &amp; play
            </button>
          </div>
        </div>
      )}
      <a className="skip-link" href="#overview">Skip to profile</a>

      <header className={`site-header ${scrolled ? "is-scrolled" : ""} ${loveActive ? "on-love" : ""}`}>
        <div className="scroll-progress" ref={progressRef} />
        <div className="nav-inner">
          <a href="#home" className="brand" aria-label="storm_tuff, back to top">
            <span className="brand-mark">ST</span>
            <span className="brand-name">storm_tuff</span>
          </a>
          <nav className="desktop-nav" aria-label="Main navigation">
            {navItems.map((item) => (
              <a key={item.id} href={`#${item.id}`} className={activeSection === item.id ? "active" : ""}>
                {item.label}
              </a>
            ))}
          </nav>
          <div className="nav-actions">
            <button className="nav-copy" type="button" onClick={() => copyText("nav", USER.username, "Username")}>
              <span>{copied === "nav" ? "Copied" : "Copy username"}</span>
              <Icon name={copied === "nav" ? "check" : "copy"} size={15} />
            </button>
            <button
              className="menu-toggle"
              type="button"
              aria-label={menuOpen ? "Close menu" : "Open menu"}
              aria-expanded={menuOpen}
              onClick={() => setMenuOpen((open) => !open)}
            >
              <Icon name={menuOpen ? "close" : "menu"} size={22} />
            </button>
          </div>
        </div>
      </header>

      <div className={`mobile-menu ${menuOpen ? "is-open" : ""} ${loveActive ? "love-menu" : ""}`} aria-hidden={!menuOpen}>
        <nav aria-label="Mobile navigation">
          {navItems.map((item, index) => (
            <a
              key={item.id}
              href={`#${item.id}`}
              onClick={() => setMenuOpen(false)}
              tabIndex={menuOpen ? 0 : -1}
              style={{ "--menu-index": index } as CSSProperties}
            >
              <span>0{index + 1}</span>{item.label}<Icon name="arrow" size={24} />
            </a>
          ))}
        </nav>
        <p>One username. All the essentials.</p>
      </div>

      <main>
        <section className="hero" id="home" ref={heroRef} aria-labelledby="hero-title">
          <div className="hero-grid" aria-hidden="true" />
          <div className="hero-orbit orbit-one" aria-hidden="true" />
          <div className="hero-orbit orbit-two" aria-hidden="true" />

          <div className="hero-inner">
            <div className="hero-eyebrow hero-enter" style={{ "--enter-delay": "80ms" } as CSSProperties}>
              <span className="status-dot" />
              Personal profile
              <span className="eyebrow-rule" />
              001
            </div>

            <div className="hero-portrait hero-enter" style={{ "--enter-delay": "240ms" } as CSSProperties}>
              <div className="portrait-disc" aria-hidden="true" />
              <Avatar className="hero-avatar" eager />
              <span className="portrait-note">THE ORIGINAL / 2048 PX</span>
            </div>

            <h1 className="hero-title" id="hero-title" aria-label="storm_tuff">
              <span className="title-line hero-enter" style={{ "--enter-delay": "160ms" } as CSSProperties}>storm<span className="title-underscore">_</span></span>
              <span className="title-line title-line-two hero-enter" style={{ "--enter-delay": "260ms" } as CSSProperties}>tuff</span>
            </h1>

            <div className="hero-bottom hero-enter" style={{ "--enter-delay": "420ms" } as CSSProperties}>
              <p className="hero-intro">
                A small corner of the internet for my username, profile picture, and account details—all in one place.
              </p>
              <div className="hero-buttons">
                <a className="button button-dark" href={PROFILE_URL} target="_blank" rel="noreferrer">
                  View profile <Icon name="arrow" />
                </a>
                <button className="button button-light" type="button" onClick={() => copyText("hero", USER.username, "Username")}>
                  {copied === "hero" ? "Username copied" : "Copy username"}
                  <Icon name={copied === "hero" ? "check" : "copy"} />
                </button>
              </div>
            </div>

            <div className="hero-meta hero-enter" style={{ "--enter-delay": "520ms" } as CSSProperties}>
              <div><span>User ID</span><strong>{USER.id}</strong></div>
              <div><span>Established</span><strong>{createdShort}</strong></div>
              <a href="#overview" className="scroll-cue">Scroll to explore <Icon name="arrowDown" size={17} /></a>
            </div>
          </div>
        </section>

        <div className="ticker" aria-hidden="true">
          <div className="ticker-track">
            {[0, 1].map((group) => (
              <div className="ticker-group" key={group}>
                <span>STORM_TUFF</span><i />
                <span>PERSONAL PROFILE</span><i />
                <span>EST. {account.created.getFullYear()}</span><i />
                <span>ONE OF ONE</span><i />
              </div>
            ))}
          </div>
        </div>

        <section className="section overview-section" id="overview" aria-labelledby="overview-title">
          <div className="container">
            <Reveal className="section-heading">
              <div className="section-index"><span>01</span> Overview</div>
              <div>
                <h2 id="overview-title">Just the <em>essentials.</em></h2>
                <p>No clutter, no invented biography. Only the public details supplied for this profile, presented clearly.</p>
              </div>
            </Reveal>

            <div className="profile-grid">
              <Reveal className="profile-card username-card" delay={0}>
                <div className="card-top"><span>Username</span><span>01 / 04</span></div>
                <strong className="username-display">storm_tuff</strong>
                <div className="card-footer">
                  <span>Also my unique handle</span>
                  <button className="round-button" type="button" aria-label="Copy username" onClick={() => copyText("card-name", USER.username, "Username")}>
                    <Icon name={copied === "card-name" ? "check" : "copy"} />
                  </button>
                </div>
              </Reveal>

              <Reveal className="profile-card id-card" delay={90}>
                <div className="card-top"><span>Unique user ID</span><span>02 / 04</span></div>
                <strong className="id-display">{USER.id}</strong>
                <div className="card-footer">
                  <span>19 digits · permanent identifier</span>
                  <button className="round-button" type="button" aria-label="Copy user ID" onClick={() => copyText("card-id", USER.id, "User ID")}>
                    <Icon name={copied === "card-id" ? "check" : "copy"} />
                  </button>
                </div>
              </Reveal>

              <Reveal className="profile-card created-card" delay={140}>
                <div className="card-top"><span>Account created</span><span>03 / 04</span></div>
                <div className="created-date">
                  <strong>{account.created.getDate()}</strong>
                  <span>{account.created.toLocaleDateString("en-US", { month: "short" })}<br />{account.created.getFullYear()}</span>
                </div>
                <p>{formatAge(account.created)} old</p>
              </Reveal>

              <Reveal className="profile-card link-card" delay={200}>
                <div className="card-top"><span>Direct profile link</span><span>04 / 04</span></div>
                <div>
                  <span className="link-card-label">Find me at</span>
                  <strong>discord.com<br />/users/…{USER.id.slice(-4)}</strong>
                </div>
                <a href={PROFILE_URL} target="_blank" rel="noreferrer" className="card-link">
                  Open full profile <Icon name="arrow" />
                </a>
              </Reveal>
            </div>
          </div>
        </section>

        <section className="visual-scene" ref={sceneRef} aria-label="Avatar feature">
          <div className="scene-sticky">
            <div className="scene-frame">
              <Avatar className="scene-avatar" />
              <div className="scene-shade" />
            </div>
            <div className="scene-caption"><span>THE PICTURE</span><span>BEHIND THE NAME</span></div>
            <div className="scene-title" aria-hidden="true">storm_tuff</div>
            <div className="scene-corner">@{USER.username}<span>PROFILE PORTRAIT</span></div>
          </div>
        </section>

        <section className="section details-section" id="details" aria-labelledby="details-title">
          <div className="container">
            <Reveal className="section-heading details-heading">
              <div className="section-index"><span>02</span> The details</div>
              <div>
                <h2 id="details-title">The ID tells<br />a <em>story.</em></h2>
                <p>A Discord ID is more than a random number. Its timestamp reveals exactly when the account was created.</p>
              </div>
            </Reveal>

            <div className="details-layout">
              <Reveal className="detail-ledger">
                <div className="ledger-row">
                  <span>Username</span>
                  <strong>{USER.username}</strong>
                  <button type="button" aria-label="Copy username from details" onClick={() => copyText("ledger-name", USER.username, "Username")}><Icon name={copied === "ledger-name" ? "check" : "copy"} /></button>
                </div>
                <div className="ledger-row">
                  <span>User ID</span>
                  <strong className="mono">{USER.id}</strong>
                  <button type="button" aria-label="Copy user ID from details" onClick={() => copyText("ledger-id", USER.id, "User ID")}><Icon name={copied === "ledger-id" ? "check" : "copy"} /></button>
                </div>
                <div className="ledger-row">
                  <span>Created</span>
                  <strong>{createdLong}</strong>
                </div>
                <div className="ledger-row">
                  <span>Exact timestamp</span>
                  <strong className="mono small-value">{account.created.toISOString()}</strong>
                </div>
                <div className="ledger-row">
                  <span>Account age</span>
                  <strong>{formatAge(account.created)}</strong>
                </div>
                <div className="ledger-note">Dates are decoded from the ID. Age is calculated against today's date in your browser.</div>
              </Reveal>

              <Reveal className="decoder-card" delay={120}>
                <div className="decoder-top"><span>SNOWFLAKE / DECODED</span><span className="decoder-light" /></div>
                <div className="decoder-number">{USER.id}</div>
                <div className="bit-bar" aria-label="64-bit ID structure: 42 bits timestamp, 5 bits worker, 5 bits process, 12 bits increment">
                  <span className="bits-timestamp" /><span className="bits-worker" /><span className="bits-process" /><span className="bits-increment" />
                </div>
                <div className="bit-legend">
                  <div><i className="legend-timestamp" /><span>Timestamp</span><strong>42 bits</strong></div>
                  <div><i className="legend-worker" /><span>Worker</span><strong>{account.workerId}</strong></div>
                  <div><i className="legend-process" /><span>Process</span><strong>{account.processId}</strong></div>
                  <div><i className="legend-increment" /><span>Increment</span><strong>{account.increment}</strong></div>
                </div>
                <button className="decoder-toggle" type="button" aria-expanded={decoderOpen} onClick={() => setDecoderOpen((open) => !open)}>
                  How is the date calculated?
                  <span className={decoderOpen ? "rotated" : ""}>+</span>
                </button>
                <div className={`decoder-answer ${decoderOpen ? "is-open" : ""}`}>
                  <div>
                    <p>The first 42 bits store milliseconds since Discord's epoch. Shift the ID right by 22 bits, add <code>1420070400000</code>, and the result is the creation timestamp.</p>
                    <code className="formula">(ID ÷ 2²²) + epoch = {account.created.toISOString()}</code>
                    <p className="decoder-disclaimer">Worker and process numbers are technical ID components, not personal details.</p>
                  </div>
                </div>
              </Reveal>
            </div>
          </div>
        </section>

        <section className="section avatar-section" id="avatar" aria-labelledby="avatar-title">
          <div className="container">
            <Reveal className="section-heading">
              <div className="section-index"><span>03</span> Avatar studio</div>
              <div>
                <h2 id="avatar-title">A different<br /><em>point of view.</em></h2>
                <p>Try a crop, shape, and backdrop. These controls only change this preview; your original avatar stays untouched.</p>
              </div>
            </Reveal>

            <div className="studio-layout">
              <Reveal className={`avatar-preview backdrop-${backdrop}`}>
                <div className="preview-coordinate top-left">PREVIEW / LIVE</div>
                <div className="preview-coordinate bottom-right">{zoom}% ZOOM</div>
                <div className={`preview-mask shape-${shape}`}>
                  <Avatar className="studio-avatar" style={{ transform: `scale(${zoom / 100})` }} />
                </div>
              </Reveal>

              <Reveal className="studio-controls" delay={120}>
                <div className="control-group">
                  <div className="control-label"><span>01</span><strong>Shape</strong></div>
                  <div className="segmented-control">
                    {(["circle", "rounded", "square"] as const).map((option) => (
                      <button key={option} type="button" className={shape === option ? "selected" : ""} aria-pressed={shape === option} onClick={() => setShape(option)}>
                        <span className={`shape-icon mini-${option}`} />{option}
                      </button>
                    ))}
                  </div>
                </div>

                <div className="control-group">
                  <div className="control-label"><span>02</span><strong>Backdrop</strong></div>
                  <div className="swatches">
                    {(["lime", "paper", "ink", "coral"] as const).map((color) => (
                      <button key={color} type="button" className={`swatch swatch-${color} ${backdrop === color ? "selected" : ""}`} aria-label={`${color} backdrop`} aria-pressed={backdrop === color} onClick={() => setBackdrop(color)}>
                        {backdrop === color && <Icon name="check" size={18} />}
                      </button>
                    ))}
                  </div>
                </div>

                <div className="control-group">
                  <div className="control-label"><span>03</span><strong>Zoom</strong><output>{zoom}%</output></div>
                  <input className="zoom-range" type="range" min="100" max="160" step="1" value={zoom} onChange={(event) => setZoom(Number(event.target.value))} aria-label="Avatar zoom" style={{ "--range-p": `${((zoom - 100) / 60) * 100}%` } as CSSProperties} />
                  <div className="range-labels"><span>100</span><span>160</span></div>
                </div>

                <button className="reset-button" type="button" onClick={resetPreview} disabled={shape === "circle" && backdrop === "lime" && zoom === 100}>
                  <Icon name="reset" size={16} /> Reset preview
                </button>

                <div className="studio-actions">
                  <CopyButton label="Copy avatar URL" copied={copied === "avatar-url"} onClick={() => copyText("avatar-url", USER.avatar, "Avatar URL")} />
                  <a className="text-link" href={USER.avatar} target="_blank" rel="noreferrer">Open original <Icon name="arrow" size={16} /></a>
                </div>
              </Reveal>
            </div>
          </div>
        </section>

        <section className="music-section" id="music" aria-labelledby="music-title">
          <div className="music-staff" aria-hidden="true"><i /><i /><i /><i /><i /></div>
          <svg className="flight-path" viewBox="0 0 800 500" fill="none" aria-hidden="true">
            <path d="M-30 440C170 430 134 94 362 170c190 63 71 271 278 195 95-35 127-121 196-146" />
            <path className="plane" d="m624 362 42-13-31 30-7 24-7-28-20-12 23-1Z" />
          </svg>
          <div className="container music-inner">
            <Reveal>
              <div className="section-index music-index"><span>04</span> Featured song</div>
              <h2 id="music-title">Come and<br /><em>fly away</em><br />with me.</h2>
            </Reveal>
            <Reveal className="music-bottom" delay={120}>
              <div className="music-description">
                <p><strong>{currentSong.title}</strong> · {currentSong.artist}</p>
              </div>
              <button className={`music-main-button ${playing ? "is-playing" : ""}`} type="button" onClick={toggleMusic} aria-pressed={playing}>
                <span className="music-button-icon"><Icon name={playing ? "pause" : "play"} size={28} /></span>
                <span><small>{playing ? "NOW PLAYING" : "READY"}</small><strong>{playing ? `Pause ${currentSong.title}` : `Play ${currentSong.title}`}</strong></span>
              </button>
            </Reveal>
            <div className="music-embed">
              <iframe
                ref={musicFrameRef}
                title={`${currentSong.title} by ${currentSong.artist} official music video`}
                src={`https://www.youtube-nocookie.com/embed/cMg8KaMdDYo?enablejsapi=1&playsinline=1&controls=1&rel=0&origin=${encodeURIComponent(window.location.origin)}`}
                onLoad={onMusicPlayerLoad}
                allow="autoplay; encrypted-media; picture-in-picture"
                referrerPolicy="strict-origin-when-cross-origin"
                allowFullScreen
              />
            </div>
          </div>
        </section>

        <section className="love-section" id="love" ref={loveSectionRef} aria-labelledby="love-title">
          <div className="heart-field" aria-hidden="true">
            {floatingHearts.map((heart, index) => (
              <span
                className="floating-heart"
                key={index}
                style={{
                  "--heart-left": `${heart.left}%`,
                  "--heart-size": `${heart.size}px`,
                  "--heart-delay": `${heart.delay}s`,
                  "--heart-duration": `${heart.duration}s`,
                  "--heart-drift": `${heart.drift}px`,
                } as CSSProperties}
              ><Icon name="heart" size={heart.size} /></span>
            ))}
          </div>
          <div className="love-glow" aria-hidden="true" />
          <div className="container love-inner">
            <Reveal className="love-heading">
              <div className="section-index love-index"><span>05</span> A little more personal</div>
              <h2 id="love-title">The person<br /><em>I love.</em></h2>
              <p>Come and fly away with me.</p>
            </Reveal>

            <div className="love-profile">
              <Reveal className="love-portrait">
                <div className="love-portrait-ring" aria-hidden="true" />
                <Avatar
                  className="love-avatar"
                  src={LOVED_USER.avatar}
                  alt="monodistx10's profile avatar"
                  initials="MX"
                />
                <span className="love-heart-badge"><Icon name="heart" size={28} /></span>
                <span className="love-portrait-caption">MY PERSON / ALWAYS</span>
              </Reveal>

              <Reveal className="love-details" delay={120}>
                <span className="love-details-label">THE ONE WHO HAS MY HEART</span>
                <h3>{LOVED_USER.username}</h3>
                <p className="love-intro">My favorite person, with a place here that is entirely his.</p>

                <div className="love-facts">
                  <div><span>Username</span><strong>{LOVED_USER.username}</strong></div>
                  <div>
                    <span>User ID</span><strong className="mono">{LOVED_USER.id}</strong>
                    <button type="button" aria-label="Copy monodistx10's user ID" onClick={() => copyText("loved-id", LOVED_USER.id, "monodistx10's user ID")}><Icon name={copied === "loved-id" ? "check" : "copy"} size={16} /></button>
                  </div>
                  <div><span>Account created</span><strong>{lovedCreatedLong}</strong></div>
                  <div><span>Account age</span><strong>{formatAge(lovedAccount.created)}</strong></div>
                </div>

                <div className="love-actions">
                  <a className="button love-button-primary" href={LOVED_PROFILE_URL} target="_blank" rel="noreferrer">Open his profile <Icon name="arrow" /></a>
                  <a className="button love-button-secondary" href={SERVER_INVITE} target="_blank" rel="noreferrer">Join his server <Icon name="arrow" /></a>
                </div>
              </Reveal>
            </div>

            <Reveal className="server-invite-card">
              <div className="server-icon"><Icon name="heart" size={28} /></div>
              <div><span>HIS SERVER</span><strong>Come hang out on his server</strong><small>discord.gg/7REzYdJ35h</small></div>
              <div className="server-card-actions">
                <button type="button" aria-label="Copy server invite" onClick={() => copyText("server", SERVER_INVITE, "Server invite")}><Icon name={copied === "server" ? "check" : "copy"} /></button>
                <a href={SERVER_INVITE} target="_blank" rel="noreferrer">Join server <Icon name="arrow" /></a>
              </div>
            </Reveal>

            <div className="love-music-status">
              <span className={`love-pulse ${playing ? "active" : ""}`}><i /><i /><i /></span>
              <div><span>{LOVE_SONG.title.toUpperCase()} · {LOVE_SONG.artist.toUpperCase()}</span><strong>{playing ? "Playing" : "Paused"}</strong></div>
              <button type="button" onClick={toggleMusic}><Icon name={playing ? "pause" : "play"} size={17} />{playing ? "Pause" : "Play"}</button>
            </div>
          </div>
        </section>

        <section className="connect-section" id="connect" aria-labelledby="connect-title">
          <div className="connect-ring" aria-hidden="true" />
          <div className="container connect-inner">
            <Reveal>
              <div className="section-index light-index"><span>06</span> Keep in touch</div>
              <h2 id="connect-title">Keep the details<br /><em>handy.</em></h2>
              <p>Save a contact card with my username and profile link, or copy everything as plain text. No email or phone details are added.</p>
            </Reveal>
            <Reveal className="connect-actions" delay={120}>
              <button className="button button-lime" type="button" onClick={saveContact}>Save contact card <Icon name="download" /></button>
              <button className="button button-outline" type="button" onClick={() => copyText("summary", profileSummary, "Profile summary")}>
                {copied === "summary" ? "Summary copied" : "Copy profile summary"} <Icon name={copied === "summary" ? "check" : "copy"} />
              </button>
              <a className="connect-profile-link" href={PROFILE_URL} target="_blank" rel="noreferrer">Or open my Discord profile <Icon name="arrow" size={17} /></a>
            </Reveal>
          </div>
        </section>
      </main>

      <footer className="site-footer">
        <div className="container footer-inner">
          <a href="#home" className="footer-brand">storm_tuff<span>↗</span></a>
          <p>Personal profile · Est. {account.created.getFullYear()}</p>
          <a href="#home" className="back-top">Back to top <span>↑</span></a>
        </div>
      </footer>

      <aside className={`music-dock ${playing ? "is-playing" : ""}`} aria-label="Music player">
        <button className="dock-play" type="button" onClick={toggleMusic} aria-label={`${playing ? "Pause" : "Play"} ${currentSong.title}`} aria-pressed={playing}>
          <Icon name={playing ? "pause" : "play"} size={18} />
        </button>
        <div className="dock-track">
          <span>{currentSong.artist.toUpperCase()} · {currentSong.title.toUpperCase()}</span>
          <strong>{playing ? currentSong.title : "Music is paused"}</strong>
        </div>
        <div className="dock-equalizer" aria-hidden="true"><i /><i /><i /><i /></div>
        <label className="dock-volume">
          <span>VOL</span>
          <input type="range" min="0" max="1" step="0.05" value={volume} onChange={(event) => changeMusicVolume(Number(event.target.value))} aria-label="Music volume" />
        </label>
      </aside>

      <div className={`toast ${toast ? "is-visible" : ""}`} role="status" aria-live="polite">
        <span className="toast-icon"><Icon name="check" size={15} /></span>{toast}
      </div>
    </div>
  );
}
