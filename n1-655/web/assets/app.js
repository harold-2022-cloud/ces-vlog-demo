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
    let conversation = visitorSession?.conversation || null;
    let conversationPending = false;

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

    const setConversationUi = (active, detail = "") => {
      convoStrip?.classList.toggle("rtc-audio-active", active);
      conversationButton?.classList.toggle("active", active);
      if (conversationButton) {
        conversationButton.textContent = conversationPending
          ? "Applying…"
          : (active ? "End conversation" : "Start conversation");
        conversationButton.disabled = conversationPending;
      }
      if (convoStatus) {
        convoStatus.textContent = active
          ? "CV75 CONVOAI · ACTIVE"
          : "CV75 CONVOAI · IDLE";
      }
      if (convoCopy) {
        convoCopy.textContent = detail || (active
          ? `CV75 microphone and speaker are using ${conversation?.rtc_channel || "a private audio channel"}. This Web page remains video-only.`
          : "Start creates a fresh visitor conversation on CV75. The browser never joins or plays the ConvoAI audio channel.");
      }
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
      // Audio belongs to the physical CV75 microphone/speaker path. The laptop
      // Web page is a video-only subscriber and never plays any RTC audio.
      if (mediaType === "audio") return;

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
        });
        rtcClient.on("user-left", (user) => {
          if (Number(user.uid) === RTSA_STREAM.publisherUid) markPublisherWaiting();
        });
        rtcClient.on("network-quality", (quality) => {
          const labels = ["Unknown", "Excellent", "Good", "Fair", "Poor", "Bad", "Disconnected"];
          if (networkStatus) networkStatus.textContent = `RTC network · ${labels[quality.downlinkNetworkQuality] || "Unknown"}`;
        });
        rtcClient.on("token-privilege-will-expire", async () => {
          const renewed = await fetchRtcCredential(webUid);
          await rtcClient.renewToken(renewed.token);
        });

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

    conversationButton?.addEventListener("click", async () => {
      if (conversationPending) return;
      if (!visitorSession?.registrationId || !visitorSession?.visitorId) {
        setConversationUi(false, "Register the visitor before starting the CV75 conversation.");
        return;
      }
      const stopping = conversation?.state === "active";
      conversationPending = true;
      setConversationUi(stopping, stopping
        ? "CV75 is stopping ConvoAI, leaving its audio RTC channel, clearing queues, and resetting the speaker…"
        : "CV75 is creating a new private ConvoAI audio channel for this visitor…");
      try {
        if (stopping) {
          conversation = await apiRequest(
            `/cv75-api/device/v1/conversations/${conversation.conversation_id}`,
            { method: "DELETE" },
          );
        } else {
          conversation = await apiRequest("/cv75-api/device/v1/conversations", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({
              registration_id: visitorSession.registrationId,
              visitor_id: visitorSession.visitorId,
            }),
          });
        }
        visitorSession.conversation = conversation?.state === "active" ? conversation : null;
        saveVisitorSession(visitorSession);
        conversationPending = false;
        setConversationUi(conversation?.state === "active");
      } catch (error) {
        conversationPending = false;
        setConversationUi(conversation?.state === "active", `CV75 conversation control failed: ${error.message}`);
      }
    });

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
        if (capture?.state === "rejected") {
          const reasons = capture.quality?.reasons?.join(", ") || "quality check failed";
          throw new Error(`CV75 rejected the photo: ${reasons}. Please retake.`);
        }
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
        };
        saveVisitorSession(visitorSession);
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
          if (request.cv75?.state !== "accepted") {
            throw new Error(request.cv75?.detail || "CV75 capture service is unavailable");
          }
          nativeCv75Pipeline = true;
          liveView?.classList.add("cv75-native-label");
          statusNode.textContent = "CV75 is capturing and checking quality…";
          const stored = await waitForCv75Capture(capture.capture_id);
          visitorSession.visitorId = stored.registration.visitor?.visitor_id;
          const imageUrl = `${stored.capture.url}?access_token=${encodeURIComponent(visitorSession.deletionToken)}`;
          updateCaptureUi(button, kind, null, imageUrl);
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
      if (conversation?.state === "active") {
        try {
          await apiRequest(`/cv75-api/device/v1/conversations/${conversation.conversation_id}`, { method: "DELETE" });
        } catch {
          setConversationUi(true, "CV75 did not confirm conversation shutdown. Try End conversation again.");
          return;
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
      conversation = null;
      window.sessionStorage.removeItem(VISITOR_SESSION_KEY);
      document.querySelector("#visitor-form")?.reset();
      setFormStatus("");
      setConversationUi(false);
      showPanel("register");
    });

    window.addEventListener("pagehide", () => {
      if (conversation?.state !== "active") return;
      fetch(`/cv75-api/device/v1/conversations/${conversation.conversation_id}`, {
        method: "DELETE",
        keepalive: true,
      }).catch(() => {});
    });

    setConversationUi(conversation?.state === "active");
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
    const leaveButton = document.querySelector("#leave-and-finalize");
    const confirmDelete = document.querySelector("#confirm-delete");

    const renderVlogState = async () => {
      if (!visitorSession?.visitorId || !visitorSession?.deletionToken) {
        document.querySelector(".visitor-summary h1").textContent = "No active visitor";
        document.querySelector(".visitor-summary span").textContent = "Complete registration first";
        document.querySelector(".visitor-summary b").textContent = "WAITING";
        deleteButton?.setAttribute("disabled", "");
        leaveButton?.setAttribute("disabled", "");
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

    leaveButton?.addEventListener("click", async () => {
      if (!visitorSession?.visitorId || !visitorSession?.deletionToken) return;
      leaveButton.setAttribute("disabled", "");
      leaveButton.textContent = "Queuing Vlog…";
      try {
        const result = await apiRequest(`/api/visitors/${visitorSession.visitorId}/leave`, {
          method: "POST",
          headers: { "X-Deletion-Token": visitorSession.deletionToken },
        });
        leaveButton.textContent = `Vlog ${result.state}`;
        await renderVlogState();
      } catch (error) {
        leaveButton.textContent = `Try again · ${error.message}`;
        leaveButton.removeAttribute("disabled");
      }
    });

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
