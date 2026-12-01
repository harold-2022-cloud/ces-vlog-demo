PRAGMA foreign_keys = ON;
PRAGMA journal_mode = WAL;
PRAGMA synchronous = FULL;

BEGIN IMMEDIATE;

CREATE TABLE IF NOT EXISTS schema_migrations (
  version INTEGER PRIMARY KEY,
  name TEXT NOT NULL,
  applied_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS devices (
  device_id TEXT PRIMARY KEY,
  device_type TEXT NOT NULL CHECK (device_type IN ('cv75', 'n1_fallback', 'booth_camera')),
  display_name TEXT NOT NULL,
  serial_number TEXT,
  state TEXT NOT NULL DEFAULT 'active' CHECK (state IN ('active', 'disabled', 'retired')),
  last_seen_at_ms INTEGER,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS runtime_sessions (
  session_id TEXT PRIMARY KEY,
  device_id TEXT NOT NULL REFERENCES devices(device_id) ON DELETE RESTRICT,
  rtc_channel TEXT NOT NULL,
  rtc_uid TEXT NOT NULL,
  rtm_uid TEXT,
  convoai_remote_uid TEXT,
  state TEXT NOT NULL CHECK (state IN ('starting', 'joined', 'reconnecting', 'stopped', 'failed')),
  started_at_ms INTEGER NOT NULL,
  stopped_at_ms INTEGER,
  last_error_code TEXT,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS registrations (
  registration_id TEXT PRIMARY KEY,
  runtime_session_id TEXT REFERENCES runtime_sessions(session_id) ON DELETE SET NULL,
  state TEXT NOT NULL CHECK (state IN (
    'submitted', 'capture_pending', 'capturing', 'uploading', 'indexing',
    'ready', 'failed', 'deleting', 'deleted'
  )),
  display_name TEXT NOT NULL,
  email TEXT,
  deletion_secret_nonce TEXT NOT NULL,
  deletion_secret_hash TEXT NOT NULL,
  failure_code TEXT,
  failure_detail TEXT,
  row_version INTEGER NOT NULL DEFAULT 1,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL,
  expires_at_ms INTEGER
);

CREATE TABLE IF NOT EXISTS consent_records (
  consent_id TEXT PRIMARY KEY,
  registration_id TEXT NOT NULL UNIQUE REFERENCES registrations(registration_id) ON DELETE CASCADE,
  notice_version TEXT NOT NULL,
  notice_sha256 TEXT NOT NULL,
  photo_allowed INTEGER NOT NULL CHECK (photo_allowed IN (0, 1)),
  vlog_allowed INTEGER NOT NULL CHECK (vlog_allowed IN (0, 1)),
  accepted_at_ms INTEGER NOT NULL,
  withdrawn_at_ms INTEGER,
  created_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS idempotency_keys (
  scope TEXT NOT NULL,
  idempotency_key TEXT NOT NULL,
  request_sha256 TEXT NOT NULL,
  response_status INTEGER,
  response_json TEXT,
  resource_type TEXT,
  resource_id TEXT,
  created_at_ms INTEGER NOT NULL,
  expires_at_ms INTEGER NOT NULL,
  PRIMARY KEY (scope, idempotency_key)
);

CREATE TABLE IF NOT EXISTS visitors (
  visitor_id TEXT PRIMARY KEY,
  registration_id TEXT NOT NULL UNIQUE REFERENCES registrations(registration_id) ON DELETE RESTRICT,
  state TEXT NOT NULL CHECK (state IN (
    'pending_index', 'ready', 'tracking', 'vlog_processing', 'complete', 'deleting'
  )),
  source_device_id TEXT NOT NULL REFERENCES devices(device_id) ON DELETE RESTRICT,
  row_version INTEGER NOT NULL DEFAULT 1,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS media_objects (
  object_id TEXT PRIMARY KEY,
  visitor_id TEXT NOT NULL REFERENCES visitors(visitor_id) ON DELETE CASCADE,
  object_kind TEXT NOT NULL CHECK (object_kind IN (
    'full_body_jpeg', 'portrait_jpeg', 'embedding', 'tracking_export',
    'clip', 'vlog_timeline', 'vlog_final'
  )),
  relative_path TEXT NOT NULL UNIQUE,
  mime_type TEXT NOT NULL,
  byte_size INTEGER NOT NULL CHECK (byte_size >= 0),
  sha256 TEXT NOT NULL,
  state TEXT NOT NULL CHECK (state IN ('staged', 'active', 'superseded', 'trash')),
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS capture_requests (
  capture_id TEXT PRIMARY KEY,
  registration_id TEXT NOT NULL REFERENCES registrations(registration_id) ON DELETE CASCADE,
  visitor_id TEXT REFERENCES visitors(visitor_id) ON DELETE SET NULL,
  device_id TEXT NOT NULL REFERENCES devices(device_id) ON DELETE RESTRICT,
  capture_kind TEXT NOT NULL CHECK (capture_kind IN ('full_body', 'portrait')),
  revision INTEGER NOT NULL DEFAULT 1 CHECK (revision > 0),
  is_active INTEGER NOT NULL DEFAULT 1 CHECK (is_active IN (0, 1)),
  state TEXT NOT NULL CHECK (state IN (
    'requested', 'capturing', 'captured', 'uploading', 'stored', 'failed', 'superseded'
  )),
  media_object_id TEXT REFERENCES media_objects(object_id) ON DELETE SET NULL,
  cv75_request_id TEXT,
  captured_at_ms INTEGER,
  capture_monotonic_ns INTEGER,
  received_at_ms INTEGER,
  failure_code TEXT,
  failure_detail TEXT,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL,
  UNIQUE (registration_id, capture_kind, revision)
);

CREATE UNIQUE INDEX IF NOT EXISTS capture_one_active_kind
  ON capture_requests(registration_id, capture_kind)
  WHERE is_active = 1;

CREATE TABLE IF NOT EXISTS conversation_sessions (
  conversation_id TEXT PRIMARY KEY,
  registration_id TEXT NOT NULL REFERENCES registrations(registration_id) ON DELETE CASCADE,
  rtc_channel TEXT NOT NULL,
  cv75_rtc_uid TEXT NOT NULL,
  graph_name TEXT NOT NULL,
  agent_request_id TEXT NOT NULL UNIQUE,
  agent_id TEXT,
  state TEXT NOT NULL CHECK (state IN ('starting', 'active', 'stopping', 'stopped', 'failed')),
  audio_uplink_enabled INTEGER NOT NULL DEFAULT 0 CHECK (audio_uplink_enabled IN (0, 1)),
  started_at_ms INTEGER NOT NULL,
  expires_at_ms INTEGER NOT NULL,
  stopped_at_ms INTEGER,
  failure_code TEXT,
  failure_detail TEXT,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE UNIQUE INDEX IF NOT EXISTS conversation_one_open_registration
  ON conversation_sessions(registration_id)
  WHERE state IN ('starting', 'active', 'stopping');

CREATE TABLE IF NOT EXISTS embeddings (
  embedding_id TEXT PRIMARY KEY,
  visitor_id TEXT NOT NULL REFERENCES visitors(visitor_id) ON DELETE CASCADE,
  source_capture_id TEXT NOT NULL REFERENCES capture_requests(capture_id) ON DELETE RESTRICT,
  media_object_id TEXT NOT NULL UNIQUE REFERENCES media_objects(object_id) ON DELETE CASCADE,
  model_name TEXT NOT NULL,
  model_version TEXT NOT NULL,
  vector_dimension INTEGER NOT NULL CHECK (vector_dimension > 0),
  is_active INTEGER NOT NULL DEFAULT 1 CHECK (is_active IN (0, 1)),
  state TEXT NOT NULL CHECK (state IN ('building', 'ready', 'failed', 'superseded')),
  quality_score REAL,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE UNIQUE INDEX IF NOT EXISTS embedding_one_active
  ON embeddings(visitor_id)
  WHERE is_active = 1;

CREATE TABLE IF NOT EXISTS tracking_events (
  tracking_event_id TEXT PRIMARY KEY,
  visitor_id TEXT NOT NULL REFERENCES visitors(visitor_id) ON DELETE CASCADE,
  camera_device_id TEXT NOT NULL REFERENCES devices(device_id) ON DELETE RESTRICT,
  source_recording_ref TEXT,
  started_at_ms INTEGER NOT NULL,
  ended_at_ms INTEGER NOT NULL,
  confidence REAL NOT NULL,
  bbox_json TEXT,
  semantic_tags_json TEXT,
  created_at_ms INTEGER NOT NULL,
  CHECK (ended_at_ms >= started_at_ms)
);

CREATE TABLE IF NOT EXISTS clips (
  clip_id TEXT PRIMARY KEY,
  visitor_id TEXT NOT NULL REFERENCES visitors(visitor_id) ON DELETE CASCADE,
  media_object_id TEXT NOT NULL UNIQUE REFERENCES media_objects(object_id) ON DELETE CASCADE,
  source_recording_ref TEXT,
  started_at_ms INTEGER NOT NULL,
  ended_at_ms INTEGER NOT NULL,
  duration_ms INTEGER NOT NULL CHECK (duration_ms >= 0),
  score REAL,
  state TEXT NOT NULL CHECK (state IN ('candidate', 'selected', 'rendered', 'failed')),
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL,
  CHECK (ended_at_ms >= started_at_ms)
);

CREATE TABLE IF NOT EXISTS vlogs (
  vlog_id TEXT PRIMARY KEY,
  visitor_id TEXT NOT NULL REFERENCES visitors(visitor_id) ON DELETE CASCADE,
  state TEXT NOT NULL CHECK (state IN ('pending', 'rendering', 'ready', 'failed', 'superseded')),
  timeline_object_id TEXT REFERENCES media_objects(object_id) ON DELETE SET NULL,
  final_object_id TEXT REFERENCES media_objects(object_id) ON DELETE SET NULL,
  target_duration_ms INTEGER NOT NULL CHECK (target_duration_ms > 0),
  actual_duration_ms INTEGER,
  failure_code TEXT,
  failure_detail TEXT,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS vlog_clip_items (
  vlog_id TEXT NOT NULL REFERENCES vlogs(vlog_id) ON DELETE CASCADE,
  clip_id TEXT NOT NULL REFERENCES clips(clip_id) ON DELETE RESTRICT,
  sequence_no INTEGER NOT NULL CHECK (sequence_no >= 0),
  trim_in_ms INTEGER NOT NULL DEFAULT 0 CHECK (trim_in_ms >= 0),
  trim_out_ms INTEGER,
  PRIMARY KEY (vlog_id, sequence_no),
  UNIQUE (vlog_id, clip_id)
);

CREATE TABLE IF NOT EXISTS deletion_jobs (
  deletion_job_id TEXT PRIMARY KEY,
  visitor_id TEXT REFERENCES visitors(visitor_id) ON DELETE SET NULL,
  registration_id TEXT,
  subject_ref_sha256 TEXT NOT NULL,
  state TEXT NOT NULL CHECK (state IN ('queued', 'moving', 'purging', 'completed', 'failed')),
  requested_at_ms INTEGER NOT NULL,
  started_at_ms INTEGER,
  completed_at_ms INTEGER,
  deleted_object_count INTEGER NOT NULL DEFAULT 0,
  deleted_byte_count INTEGER NOT NULL DEFAULT 0,
  failure_code TEXT,
  failure_detail TEXT,
  created_at_ms INTEGER NOT NULL,
  updated_at_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS deletion_items (
  deletion_job_id TEXT NOT NULL REFERENCES deletion_jobs(deletion_job_id) ON DELETE CASCADE,
  item_no INTEGER NOT NULL,
  object_kind TEXT NOT NULL,
  original_relative_path TEXT NOT NULL,
  trash_relative_path TEXT,
  byte_size INTEGER NOT NULL DEFAULT 0,
  sha256 TEXT,
  state TEXT NOT NULL CHECK (state IN ('pending', 'moved', 'purged', 'failed')),
  PRIMARY KEY (deletion_job_id, item_no)
);

CREATE TABLE IF NOT EXISTS audit_events (
  audit_event_id TEXT PRIMARY KEY,
  event_type TEXT NOT NULL,
  request_id TEXT,
  resource_type TEXT,
  resource_ref_sha256 TEXT,
  actor_type TEXT NOT NULL CHECK (actor_type IN ('browser', 'n1_service', 'cv75', 'operator', 'system')),
  result TEXT NOT NULL CHECK (result IN ('success', 'failure')),
  detail_json TEXT,
  created_at_ms INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS registrations_state_idx ON registrations(state, updated_at_ms);
CREATE INDEX IF NOT EXISTS visitors_state_idx ON visitors(state, updated_at_ms);
CREATE INDEX IF NOT EXISTS media_objects_visitor_idx ON media_objects(visitor_id, object_kind, state);
CREATE INDEX IF NOT EXISTS captures_registration_idx ON capture_requests(registration_id, state);
CREATE INDEX IF NOT EXISTS conversations_registration_idx ON conversation_sessions(registration_id, started_at_ms);
CREATE INDEX IF NOT EXISTS tracking_visitor_time_idx ON tracking_events(visitor_id, started_at_ms);
CREATE INDEX IF NOT EXISTS clips_visitor_state_idx ON clips(visitor_id, state);
CREATE INDEX IF NOT EXISTS vlogs_visitor_state_idx ON vlogs(visitor_id, state);
CREATE INDEX IF NOT EXISTS deletion_jobs_state_idx ON deletion_jobs(state, requested_at_ms);
CREATE INDEX IF NOT EXISTS audit_events_created_idx ON audit_events(created_at_ms);

INSERT OR IGNORE INTO schema_migrations(version, name, applied_at_ms)
VALUES (1, 'initial visitor and vlog data model', CAST(strftime('%s', 'now') AS INTEGER) * 1000);

INSERT OR IGNORE INTO schema_migrations(version, name, applied_at_ms)
VALUES (2, 'conversation session and cv75 audio gate', CAST(strftime('%s', 'now') AS INTEGER) * 1000);

COMMIT;
