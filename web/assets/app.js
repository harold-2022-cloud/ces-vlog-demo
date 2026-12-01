(() => {
  const page = document.body.dataset.page;
  const isLocalDemoOrigin = ["localhost", "127.0.0.1"].includes(window.location.hostname);

  const RTSA_STREAM = Object.freeze({
    channel: "ces-vlog-live",
    publisherUid: 4001,
    tokenEndpoint: window.location.protocol === "https:" || isLocalDemoOrigin
      ? `${window.location.origin}/api/token/generate`
      : `${window.location.protocol}//${window.location.hostname}:8081/token/generate`,
  });
  const VISITOR_SESSION_KEY = "ces-vlog-current-visitor";
  const NOTICE_VERSION = "ces-demo-2026-12-01";
  const NOTICE_SHA256 = "fb1abe159e45a3cb96a621bca97fd52b8e2da2d1f985ec6ec941348ce7033e9e";

  const readVisitorSession = () => {
    try {
      return JSON.parse(window.sessionStorage.getItem(VISITOR_SESSION_KEY) || "null");
    } catch {
      return null;
    }
  };

  const saveVisitorSession = (value) => {
    window.sessionStorage.setItem(VISITOR_SESSION_KEY, JSON.stringify(value));
  };

  const apiRequest = async (url, options = {}) => {
    const response = await fetch(url, options);
    const contentType = response.headers.get("content-type") || "";
    const payload = contentType.includes("application/json") ? await response.json() : await response.text();
    if (!response.ok) {
      const message = payload?.error?.message || payload?.message || payload || `HTTP ${response.status}`;
      throw new Error(message);
    }
    return payload;
  };

  const tickClock = () => {
    const node = document.querySelector("#timecode");
    if (!node) return;
    const now = new Date();
    node.textContent = `${String(now.getHours()).padStart(2, "0")}:${String(now.getMinutes()).padStart(2, "0")}:${String(now.getSeconds()).padStart(2, "0")}.${String(now.getMilliseconds()).padStart(3, "0")}`;
  };
  tickClock();
  setInterval(tickClock, 83);

  if (page === "registration") {
    const panels = [...document.querySelectorAll("[data-panel]")];
    const steps = [...document.querySelectorAll(".step")];
    let bodyCaptured = false;
    let portraitCaptured = false;
    let rtcClient = null;
    let rtcJoined = false;
    let rtcJoining = false;
    let webUid = null;
    let publisherVideoActive = false;
    let visitorSession = readVisitorSession();
    let nativeCv75Pipeline = false;
    let conversationActive = false;
    let conversationPlaybackEnabled = false;
    let conversationPending = false;
    let conversationPendingAction = "";
    const conversationAudioTracks = new Map();

    const liveView = document.querySelector("#live-view");
    const connectPanel = document.querySelector("#rtc-connect-panel");
    const connectButton = document.querySelector("#connect-rtc");
    const statusTitle = document.querySelector("#rtc-status-title");
    const statusDetail = document.querySelector("#rtc-status-detail");
    const networkStatus = document.querySelector("#network-status");
    const livePill = document.querySelector("#live-pill");
    const rtcHealth = document.querySelector("#rtc-health");
    const publisherHealth = document.querySelector("#publisher-health");
    const convoStatus = document.querySelector("#convo-status");
    const convoCopy = document.querySelector("#convo-copy");
    const convoStrip = document.querySelector(".convo-strip");
    const conversationButton = document.querySelector("#conversation-toggle");

    const setConversationUi = (state, detail = "") => {
      conversationActive = state === "active";
      convoStrip?.classList.toggle("conversation-active", conversationActive);
      conversationButton?.classList.toggle("active", conversationActive);
      if (conversationButton) {
        conversationButton.textContent = conversationPending
          ? (conversationPendingAction === "stop" ? "Ending…" : "Starting…")
          : (conversationActive ? "End conversation" : (visitorSession?.registrationId ? "Start conversation" : "Register to start"));
        conversationButton.disabled = conversationPending || !visitorSession?.registrationId;
      }
      if (convoStatus) {
        convoStatus.textContent = conversationActive
          ? "CONVOAI · RTSA MIC UPLINK ON"
          : "CONVOAI · MIC UPLINK OFF";
      }
      if (convoCopy) {
        convoCopy.textContent = detail || (conversationActive
          ? "CV75 is sending 20 ms PCM frames to ConvoAI. Press End conversation to stop uplink and reset the speaker."
          : "CV75 microphone/AEC remains running locally; PCM is not published to RTSA.");
      }
    };

    const stopConversationAudioPlayback = () => {
      conversationAudioTracks.forEach((track) => track?.stop?.());
    };

    const playConversationAudio = () => {
      if (!conversationActive || !conversationPlaybackEnabled) return;
      window.AgoraRTC?.resumeAudioContext?.();
      conversationAudioTracks.forEach((track) => track?.play?.());
    };

    const setHealth = (node, good, label) => {
      if (!node) return;
      node.querySelector("i")?.classList.toggle("good", good);
      const text = node.querySelector("span");
      if (text) text.textContent = label;
    };

    const showRtcStatus = (title, detail, state = "waiting") => {
      if (statusTitle) statusTitle.textContent = title;
      if (statusDetail) statusDetail.textContent = detail;
      connectPanel?.classList.remove("hidden", "error", "waiting");
      connectPanel?.classList.add(state);
    };

    const allocateWebUid = () => {
      const saved = Number(window.sessionStorage.getItem("ces-vlog-web-uid"));
      if (Number.isInteger(saved) && saved > 10000 && saved !== RTSA_STREAM.publisherUid) return saved;
      const random = new Uint32Array(1);
      window.crypto.getRandomValues(random);
      const uid = 10000 + (random[0] % 900000000);
      window.sessionStorage.setItem("ces-vlog-web-uid", String(uid));
      return uid;
    };

    const fetchRtcCredential = async (uid) => {
      const response = await fetch(RTSA_STREAM.tokenEndpoint, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          request_id: `web-rtc-${Date.now()}-${uid}`,
          channel_name: RTSA_STREAM.channel,
          uid,
        }),
      });
      if (!response.ok) throw new Error(`token API returned HTTP ${response.status}`);
      const payload = await response.json();
      if (String(payload?.code) !== "0" || !payload?.data?.appId || !payload?.data?.token) {
        throw new Error(payload?.msg || "token API returned an invalid response");
      }
      return payload.data;
    };

    const markPublisherWaiting = () => {
      publisherVideoActive = false;
      liveView?.classList.remove("rtc-connected");
      livePill?.classList.add("offline");
      if (livePill) livePill.textContent = "WAITING";
      setHealth(publisherHealth, false, `UID ${RTSA_STREAM.publisherUid} WAITING`);
      showRtcStatus(
        "RTC joined — waiting for RTSA publisher",
        `Channel ${RTSA_STREAM.channel} · publisher UID ${RTSA_STREAM.publisherUid}`,
      );
    };

    const subscribeToPublishedTrack = async (user, mediaType) => {
      const remoteUid = Number(user.uid);
      if (mediaType === "video" && remoteUid !== RTSA_STREAM.publisherUid) return;
      // The Web page never plays the CV75 microphone publisher. It only plays
      // a ConvoAI remote track while a user-controlled conversation is active.
      if (mediaType === "audio" && remoteUid === RTSA_STREAM.publisherUid) return;

      await rtcClient.subscribe(user, mediaType);
      if (mediaType === "video" && user.videoTrack) {
        publisherVideoActive = true;
        user.videoTrack.play("rtc-video-player", { fit: "contain", mirror: false });
        liveView?.classList.add("rtc-connected");
        connectPanel?.classList.add("hidden");
        livePill?.classList.remove("offline");
        if (livePill) livePill.textContent = "RTSA LIVE";
        if (networkStatus) networkStatus.textContent = "First H.264 frame received";
        setHealth(publisherHealth, true, `UID ${remoteUid} VIDEO`);
      }

      if (mediaType === "audio" && user.audioTrack) {
        conversationAudioTracks.set(remoteUid, user.audioTrack);
        if (conversationActive && conversationPlaybackEnabled) {
          user.audioTrack.play();
          if (convoCopy) convoCopy.textContent = `ConvoAI audio UID ${remoteUid} is playing. End conversation resets CV75 speaker playback.`;
        }
      }
    };

    const connectRtsaStream = async () => {
      if (rtcJoining) return;
      if (rtcJoined) {
        await window.AgoraRTC?.resumeAudioContext?.();
        connectPanel?.classList.add("hidden");
        return;
      }
      if (!window.AgoraRTC) {
        showRtcStatus("Agora Web SDK did not load", "Check assets/agora-rtc-sdk-ng.js on N1-655.", "error");
        return;
      }
      const hasReceiveApis = typeof window.RTCPeerConnection === "function" && typeof window.WebSocket === "function";
      if (!hasReceiveApis) {
        showRtcStatus("This browser is missing WebRTC receive APIs", "Use a current Chrome or Edge browser.", "error");
        return;
      }

      const fullSystemSupport = window.AgoraRTC.checkSystemRequirements();
      let compatibilityDetail = `Channel ${RTSA_STREAM.channel}`;
      if (!fullSystemSupport) {
        compatibilityDetail = window.isSecureContext
          ? "Agora compatibility check was incomplete; attempting receive-only RTC."
          : "HTTP has no camera/microphone API; attempting receive-only RTC without local capture.";
        showRtcStatus("Starting receive-only RTC mode", compatibilityDetail);
      }

      rtcJoining = true;
      connectButton?.setAttribute("disabled", "");
      setHealth(rtcHealth, false, "RTC CONNECTING");
      showRtcStatus("Requesting subscriber token", compatibilityDetail);
      try {
        webUid = allocateWebUid();
        const credential = await fetchRtcCredential(webUid);
        rtcClient = window.AgoraRTC.createClient({ mode: "rtc", codec: "h264" });

        rtcClient.on("connection-state-change", (currentState) => {
          const connected = currentState === "CONNECTED";
          setHealth(rtcHealth, connected, `RTC ${currentState}`);
        });
        rtcClient.on("user-published", (user, mediaType) => {
          subscribeToPublishedTrack(user, mediaType).catch((error) => {
            showRtcStatus("RTC subscribe failed", error.message, "error");
          });
        });
        rtcClient.on("user-unpublished", (user, mediaType) => {
          if (Number(user.uid) === RTSA_STREAM.publisherUid && mediaType === "video") markPublisherWaiting();
          if (mediaType === "audio") {
            conversationAudioTracks.get(Number(user.uid))?.stop?.();
            conversationAudioTracks.delete(Number(user.uid));
          }
        });
        rtcClient.on("user-left", (user) => {
          if (Number(user.uid) === RTSA_STREAM.publisherUid) markPublisherWaiting();
          conversationAudioTracks.get(Number(user.uid))?.stop?.();
          conversationAudioTracks.delete(Number(user.uid));
        });
        rtcClient.on("network-quality", (quality) => {
          const labels = ["Unknown", "Excellent", "Good", "Fair", "Poor", "Bad", "Disconnected"];
          if (networkStatus) networkStatus.textContent = `RTC network · ${labels[quality.downlinkNetworkQuality] || "Unknown"}`;
        });
        rtcClient.on("token-privilege-will-expire", async () => {
          const renewed = await fetchRtcCredential(webUid);
          await rtcClient.renewToken(renewed.token);
        });

        window.AgoraRTC.onAutoplayFailed = () => {
          showRtcStatus("Click to enable RTC audio", "Video is connected; the browser blocked automatic audio playback.");
          if (connectButton) connectButton.textContent = "Enable audio";
        };

        await rtcClient.join(credential.appId, RTSA_STREAM.channel, credential.token, webUid);
        rtcJoined = true;
        setHealth(rtcHealth, true, "RTC CONNECTED");
        if (!publisherVideoActive) markPublisherWaiting();
        if (connectButton) connectButton.textContent = "Live stream connected";
      } catch (error) {
        showRtcStatus("Unable to connect to RTSA stream", error.message, "error");
        setHealth(rtcHealth, false, "RTC ERROR");
      } finally {
        rtcJoining = false;
        connectButton?.removeAttribute("disabled");
      }
    };

    connectButton?.addEventListener("click", connectRtsaStream);
    window.addEventListener("beforeunload", () => rtcClient?.leave());
    window.setTimeout(connectRtsaStream, 150);

    const showPanel = (name) => {
      const order = ["register", "capture", "label"];
      const activeIndex = order.indexOf(name);
      panels.forEach((panel) => panel.classList.toggle("active", panel.dataset.panel === name));
      steps.forEach((step, index) => {
        step.classList.toggle("active", step.dataset.stepTarget === name);
        step.classList.toggle("complete", index < activeIndex);
      });
    };

    document.querySelectorAll("[data-step-target]").forEach((node) => {
      node.addEventListener("click", () => showPanel(node.dataset.stepTarget));
    });

    const formStatus = document.querySelector("#form-status");
    const completeButton = document.querySelector("#complete-registration");

    const setFormStatus = (message, error = false) => {
      if (!formStatus) return;
      formStatus.textContent = message;
      formStatus.classList.toggle("error", error);
    };

    const authHeaders = (extra = {}) => ({
      ...extra,
      "X-Deletion-Token": visitorSession?.deletionToken || "",
    });

    const syncConversationState = async () => {
      if (!visitorSession?.registrationId || !visitorSession?.deletionToken) {
        setConversationUi("idle");
        return;
      }
      try {
        const current = await apiRequest(
          `/api/registrations/${visitorSession.registrationId}/conversation`,
          { headers: authHeaders() },
        );
        visitorSession.conversationId = current.conversation_id || null;
        visitorSession.conversationActive = current.state === "active" && current.audio_uplink_enabled === true;
        conversationPlaybackEnabled = visitorSession.conversationActive;
        saveVisitorSession(visitorSession);
        setConversationUi(visitorSession.conversationActive ? "active" : "idle");
        if (visitorSession.conversationActive) playConversationAudio();
      } catch (error) {
        setConversationUi("idle", `Unable to read conversation state: ${error.message}`);
      }
    };

    conversationButton?.addEventListener("click", async () => {
      if (conversationPending || !visitorSession?.registrationId) return;
      const wasActive = conversationActive;
      conversationPending = true;
      conversationPendingAction = wasActive ? "stop" : "start";
      if (wasActive) {
        conversationActive = false;
        conversationPlaybackEnabled = false;
        stopConversationAudioPlayback();
      }
      setConversationUi("idle", wasActive
        ? "Closing CV75 RTSA uplink and resetting speaker…"
        : "Starting ConvoAI, then opening the CV75 RTSA audio gate…");
      try {
        const result = await apiRequest(
          `/api/registrations/${visitorSession.registrationId}/conversation`,
          { method: wasActive ? "DELETE" : "POST", headers: authHeaders() },
        );
        visitorSession.conversationId = result.conversation_id || null;
        visitorSession.conversationActive = result.state === "active" && result.audio_uplink_enabled === true;
        conversationPlaybackEnabled = visitorSession.conversationActive;
        visitorSession.updatedAtMs = Date.now();
        saveVisitorSession(visitorSession);
        conversationPending = false;
        conversationPendingAction = "";
        setConversationUi(visitorSession.conversationActive ? "active" : "idle");
        if (visitorSession.conversationActive) playConversationAudio();
        else stopConversationAudioPlayback();
      } catch (error) {
        conversationPending = false;
        conversationPendingAction = "";
        // If End was not confirmed, keep the control in its conservative
        // active state so the next click retries DELETE instead of starting a
        // second conversation. Browser audio remains stopped.
        setConversationUi(wasActive ? "active" : "idle", wasActive
          ? `End was not confirmed: ${error.message}. Press End conversation to retry; CV75 expiry remains the final safety net.`
          : `Conversation control failed: ${error.message}`);
      }
    });

    const captureRtcFrame = async () => {
      const video = document.querySelector("#rtc-video-player video");
      if (!video || video.readyState < HTMLMediaElement.HAVE_CURRENT_DATA || !video.videoWidth) {
        throw new Error("RTC video frame is not ready. Wait for RTSA LIVE, then capture again.");
      }
      const canvas = document.createElement("canvas");
      canvas.width = video.videoWidth;
      canvas.height = video.videoHeight;
      const context = canvas.getContext("2d", { alpha: false });
      context.drawImage(video, 0, 0, canvas.width, canvas.height);
      return new Promise((resolve, reject) => {
        canvas.toBlob(
          (blob) => blob ? resolve(blob) : reject(new Error("Browser could not encode the RTC frame as JPEG.")),
          "image/jpeg",
          0.92,
        );
      });
    };

    const updateCaptureUi = (button, kind, blob = null, imageUrl = "") => {
      button.classList.add("captured");
      const preview = button.querySelector(".capture-preview");
      if (preview && (blob || imageUrl)) {
        const source = blob ? URL.createObjectURL(blob) : imageUrl;
        preview.style.backgroundImage = `url(${source})`;
      }
      if (kind === "full_body") {
        bodyCaptured = true;
        document.querySelector("#body-status").textContent = "Stored on N1 · Retake";
      } else {
        portraitCaptured = true;
        document.querySelector("#portrait-status").textContent = "Stored on N1 · Retake";
      }
    };

    const waitForCv75Capture = async (captureId) => {
      for (let attempt = 0; attempt < 40; attempt += 1) {
        const registration = await apiRequest(
          `/api/registrations/${visitorSession.registrationId}`,
          { headers: authHeaders() },
        );
        const capture = registration.captures.find((item) => item.capture_id === captureId);
        if (capture?.state === "stored") return { registration, capture };
        if (capture?.state === "failed") {
          throw new Error(capture.failure_code || "CV75 capture failed");
        }
        await new Promise((resolve) => window.setTimeout(resolve, 500));
      }
      throw new Error("Timed out waiting for CV75 JPEG upload");
    };

    document.querySelector("#visitor-form")?.addEventListener("submit", async (event) => {
      event.preventDefault();
      const submitButton = event.submitter;
      const displayName = document.querySelector("#display-name")?.value.trim();
      const email = document.querySelector("#visitor-email")?.value.trim();
      if (!displayName) {
        setFormStatus("Display name is required.", true);
        return;
      }
      if (!document.querySelector("#consent")?.checked) {
        setFormStatus("Photo and local Vlog consent is required for this demo.", true);
        return;
      }
      submitButton?.setAttribute("disabled", "");
      setFormStatus("Saving registration on N1-655…");
      try {
        const idempotencyKey = window.crypto.randomUUID?.() || `web-${Date.now()}-${Math.random()}`;
        const result = await apiRequest("/api/registrations", {
          method: "POST",
          headers: { "Content-Type": "application/json", "Idempotency-Key": idempotencyKey },
          body: JSON.stringify({
            display_name: displayName,
            email,
            consent: {
              photo_allowed: true,
              vlog_allowed: true,
              notice_version: NOTICE_VERSION,
              notice_sha256: NOTICE_SHA256,
            },
          }),
        });
        visitorSession = {
          registrationId: result.registration_id,
          visitorId: result.visitor_id,
          deletionToken: result.deletion_token,
          displayName,
          updatedAtMs: Date.now(),
          conversationId: null,
          conversationActive: false,
        };
        saveVisitorSession(visitorSession);
        setConversationUi("idle");
        setFormStatus(`Registration ${result.registration_id} saved.`);
        showPanel("capture");
      } catch (error) {
        setFormStatus(`Registration failed: ${error.message}`, true);
      } finally {
        submitButton?.removeAttribute("disabled");
      }
    });

    document.querySelectorAll("[data-capture]").forEach((button) => {
      button.addEventListener("click", async () => {
        if (!visitorSession?.registrationId || !visitorSession?.deletionToken) {
          setFormStatus("Submit visitor information before capturing.", true);
          showPanel("register");
          return;
        }
        const kind = button.dataset.capture === "body" ? "full_body" : "portrait";
        const statusNode = document.querySelector(kind === "full_body" ? "#body-status" : "#portrait-status");
        button.setAttribute("disabled", "");
        statusNode.textContent = "Requesting CV75 capture…";
        try {
          const request = await apiRequest(`/api/registrations/${visitorSession.registrationId}/captures`, {
            method: "POST",
            headers: authHeaders({ "Content-Type": "application/json" }),
            body: JSON.stringify({ capture_types: [kind] }),
          });
          const capture = request.captures[0];
          if (request.cv75?.state === "accepted") {
            nativeCv75Pipeline = true;
            liveView?.classList.add("cv75-native-label");
            statusNode.textContent = "CV75 is capturing and uploading…";
            const stored = await waitForCv75Capture(capture.capture_id);
            visitorSession.visitorId = stored.registration.visitor?.visitor_id;
            const imageUrl = `${stored.capture.url}?access_token=${encodeURIComponent(visitorSession.deletionToken)}`;
            updateCaptureUi(button, kind, null, imageUrl);
          } else if (request.cv75?.state === "browser_simulation") {
            statusNode.textContent = "Simulation: reading RTC frame…";
            const jpeg = await captureRtcFrame();
            statusNode.textContent = "Simulation: uploading JPEG to N1…";
            const stored = await apiRequest(capture.upload_url, {
              method: "POST",
              headers: authHeaders({
                "Content-Type": "image/jpeg",
                "X-Captured-At-Ms": String(Date.now()),
              }),
              body: jpeg,
            });
            visitorSession.visitorId = stored.visitor_id;
            updateCaptureUi(button, kind, jpeg);
          } else {
            throw new Error(request.cv75?.detail || "CV75 capture service is unavailable");
          }
          visitorSession.updatedAtMs = Date.now();
          saveVisitorSession(visitorSession);
        } catch (error) {
          statusNode.textContent = `Capture failed · ${error.message}`;
        } finally {
          button.removeAttribute("disabled");
        }
      });
    });

    completeButton?.addEventListener("click", async () => {
      if (!bodyCaptured || !portraitCaptured) {
        setFormStatus("Both full-body and portrait JPEGs must be stored before completion.", true);
        if (!bodyCaptured) document.querySelector("#body-status").textContent = "Capture required";
        if (!portraitCaptured) document.querySelector("#portrait-status").textContent = "Capture required";
        return;
      }
      completeButton.setAttribute("disabled", "");
      try {
        const saved = await apiRequest(`/api/registrations/${visitorSession.registrationId}`, {
          headers: authHeaders(),
        });
        if (!saved.visitor?.visitor_id || saved.state !== "ready") {
          throw new Error(`N1 registration state is ${saved.state}`);
        }
        visitorSession.visitorId = saved.visitor.visitor_id;
        visitorSession.updatedAtMs = Date.now();
        saveVisitorSession(visitorSession);
        const name = saved.display_name;
        document.querySelector("#saved-name").textContent = name;
        document.querySelector("#registration-id").textContent = saved.registration_id;
        if (!nativeCv75Pipeline) {
          document.querySelector("#face-label").textContent = `${name} · simulated`;
          document.querySelector(".face-box").classList.add("registered");
        }
        showPanel("label");
      } catch (error) {
        setFormStatus(`Unable to complete registration: ${error.message}`, true);
      } finally {
        completeButton.removeAttribute("disabled");
      }
    });

    document.querySelector("#new-visitor")?.addEventListener("click", async () => {
      if (conversationActive && visitorSession?.registrationId) {
        stopConversationAudioPlayback();
        try {
          await apiRequest(`/api/registrations/${visitorSession.registrationId}/conversation`, {
            method: "DELETE",
            headers: authHeaders(),
          });
        } catch {
          // CV75 has an expiry watchdog; the UI still clears the local session.
        }
      }
      bodyCaptured = false;
      portraitCaptured = false;
      document.querySelectorAll(".capture-slot").forEach((slot) => slot.classList.remove("captured"));
      document.querySelector("#body-status").textContent = "Ready to capture";
      document.querySelector("#portrait-status").textContent = "Ready to capture";
      document.querySelector("#face-label").textContent = "Unknown visitor · 96%";
      document.querySelector(".face-box").classList.remove("registered");
      liveView?.classList.remove("cv75-native-label");
      nativeCv75Pipeline = false;
      visitorSession = null;
      conversationActive = false;
      conversationPlaybackEnabled = false;
      conversationPending = false;
      conversationPendingAction = "";
      stopConversationAudioPlayback();
      window.sessionStorage.removeItem(VISITOR_SESSION_KEY);
      document.querySelector("#visitor-form")?.reset();
      setFormStatus("");
      setConversationUi("idle");
      showPanel("register");
    });

    window.addEventListener("pagehide", () => {
      if (!conversationActive || !visitorSession?.registrationId) return;
      stopConversationAudioPlayback();
      fetch(`/api/registrations/${visitorSession.registrationId}/conversation`, {
        method: "DELETE",
        headers: authHeaders(),
        keepalive: true,
      }).catch(() => {});
    });

    syncConversationState();
  }

  if (page === "vlog") {
    const video = document.querySelector("#vlog-video");
    const fallback = document.querySelector(".video-fallback");

    video?.addEventListener("error", () => fallback?.classList.add("show"));
    document.querySelector("#replay-vlog")?.addEventListener("click", () => {
      if (!video) return;
      video.currentTime = 0;
      video.play().catch(() => fallback?.classList.add("show"));
    });
    document.querySelector("#fullscreen-vlog")?.addEventListener("click", () => video?.requestFullscreen?.());

    const dialog = document.querySelector("#delete-dialog");
    const visitorSession = readVisitorSession();
    const deleteButton = document.querySelector("#delete-data");
    const confirmDelete = document.querySelector("#confirm-delete");

    const renderVlogState = async () => {
      if (!visitorSession?.visitorId || !visitorSession?.deletionToken) {
        document.querySelector(".visitor-summary h1").textContent = "No active visitor";
        document.querySelector(".visitor-summary span").textContent = "Complete registration first";
        document.querySelector(".visitor-summary b").textContent = "WAITING";
        deleteButton?.setAttribute("disabled", "");
        fallback?.classList.add("show");
        fallback.querySelector("strong").textContent = "No visitor session selected";
        fallback.querySelector("small").textContent = "Open the registration screen and store both photos first.";
        return;
      }
      try {
        const vlog = await apiRequest(`/api/visitors/${visitorSession.visitorId}/vlog`, {
          headers: { "X-Deletion-Token": visitorSession.deletionToken },
        });
        document.querySelector(".visitor-summary h1").textContent = vlog.display_name;
        document.querySelector(".visitor-summary span").textContent = vlog.registration_id;
        document.querySelector(".visitor-summary b").textContent = vlog.vlog.state.toUpperCase();
        document.querySelector(".video-toolbar strong").textContent = `${vlog.display_name}'s CES Vlog`;
        const initials = vlog.display_name.split(/\s+/).slice(0, 2).map((part) => part[0]).join("").toUpperCase();
        document.querySelector(".visitor-summary .identity-avatar").textContent = initials || "V";
        const finalObject = vlog.objects.find((item) => item.object_kind === "vlog_final");
        if (finalObject) {
          document.querySelector("#vlog-ready-pill").textContent = "READY";
          document.querySelector("#vlog-process-label").textContent = "Complete";
          const durationMs = Number(vlog.vlog.actual_duration_ms || 0);
          document.querySelector("#vlog-duration").textContent = durationMs
            ? `00:${String(Math.round(durationMs / 1000)).padStart(2, "0")}`
            : "READY";
          const source = video.querySelector("source") || document.createElement("source");
          source.src = `${finalObject.url}?access_token=${encodeURIComponent(visitorSession.deletionToken)}`;
          source.type = finalObject.mime_type;
          if (!source.parentNode) video.appendChild(source);
          video.load();
          fallback?.classList.remove("show");
        } else {
          document.querySelector("#vlog-ready-pill").textContent = "PENDING";
          document.querySelector("#vlog-process-label").textContent = "Waiting for artifacts";
          document.querySelector(".timeline-card").style.display = "none";
          fallback?.classList.add("show");
          fallback.querySelector("strong").textContent = "Photos stored — Vlog is pending";
          fallback.querySelector("small").textContent = "Tracking, clip selection and final rendering have not uploaded a Vlog yet.";
        }
      } catch (error) {
        fallback?.classList.add("show");
        fallback.querySelector("strong").textContent = "Unable to load visitor data";
        fallback.querySelector("small").textContent = error.message;
      }
    };
    renderVlogState();

    document.querySelector("#delete-data")?.addEventListener("click", () => dialog?.showModal());
    confirmDelete?.addEventListener("click", async (event) => {
      event.preventDefault();
      if (!visitorSession?.visitorId || !visitorSession?.deletionToken) return;
      confirmDelete.setAttribute("disabled", "");
      confirmDelete.textContent = "Deleting…";
      try {
        const result = await apiRequest(`/api/visitors/${visitorSession.visitorId}`, {
          method: "DELETE",
          headers: { "X-Deletion-Token": visitorSession.deletionToken },
        });
        if (result.state !== "completed") throw new Error(`Deletion state is ${result.state}`);
        dialog?.close();
        document.querySelector(".visitor-summary").innerHTML = '<div><small>SESSION REMOVED</small><h1>Visitor data deleted</h1><span>No local record remains.</span></div>';
        document.querySelector(".privacy-card").innerHTML = '<small>DELETION COMPLETE</small><h2>All visitor data was removed</h2><p>Registration, photos, face embedding, clips and rendered Vlog are no longer stored on this N1-655.</p>';
        video?.pause();
        fallback?.classList.add("show");
        fallback.querySelector("strong").textContent = "Vlog deleted";
        fallback.querySelector("small").textContent = "No local media remains for this visitor.";
        window.sessionStorage.removeItem(VISITOR_SESSION_KEY);
      } catch (error) {
        confirmDelete.textContent = `Delete failed · ${error.message}`;
        confirmDelete.removeAttribute("disabled");
      }
    });
  }
})();
