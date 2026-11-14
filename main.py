import asyncio
import io
import os
import re
import secrets
import wave

from fastapi import (
    FastAPI,
    File,
    Header,
    HTTPException,
    UploadFile,
)
from fastapi.responses import Response
from openai import (
    AsyncOpenAI,
    APIConnectionError,
    APIStatusError,
)


# ==========================================
# SEADED
# ==========================================

# Salajased võtmed loen Renderi keskkonnamuutujatest.
# Võtmete väärtusi sellesse faili ei kirjuta.

api_key = os.getenv(
    "OPENAI_API_KEY", ""
).strip()

robot_token = os.getenv(
    "ROBI_TOKEN", ""
).strip()

if not api_key:
    raise RuntimeError(
        "Add OPENAI_API_KEY in Render Environment"
    )

if len(robot_token) < 24:
    raise RuntimeError(
        "ROBI_TOKEN must contain at least 24 characters"
    )

speech_model = os.getenv(
    "TRANSCRIBE_MODEL",
    "gpt-4o-mini-transcribe"
).strip()

answer_model = os.getenv(
    "AI_MODEL",
    "gpt-4.1-mini"
).strip()

if not speech_model or not answer_model:
    raise RuntimeError(
        "TRANSCRIBE_MODEL and AI_MODEL must not be empty"
    )

client = AsyncOpenAI(
    api_key=api_key,
    timeout=45.0,
    max_retries=0,
)

app = FastAPI(
    title="Robi AI server",
    version="4-audio-debug",
)

# Töötlen korraga ühte häälepäringut.
request_lock = asyncio.Lock()

max_audio_bytes = 1024 * 1024

# Säilitan ainult viimase kontrollimiseks vajaliku salvestuse.
# Salvestus asub RAM-is ja kaob serveri taaskäivitamisel.
last_audio = b""
last_audio_stage = ""


# ==========================================
# ROBI VASTAMISE JUHISED
# ==========================================

robi_instructions = """
Sa oled Robi, sõbralik lauapealne tehisintellektil põhinev assistent.

Vasta kasutaja küsimuse keeles.
Kasuta lihtsat ja arusaadavat sõnastust.
Vasta tavaliselt 1–3 lühikese lausega.
Vastus kuvatakse väikesel ekraanil ja hiljem loetakse ette.
Ära kasuta Markdowni, tabeleid ega emotikone.

Sul ei ole praegu ligipääsu roboti anduritele, ilmateenusele,
kasutaja märkmetele ega meeldetuletuste süsteemile.

Ära mõtle välja praegust ilma, kellaaega ega andurite näite.
Kui nendele andmetele pole ligipääsu, ütle seda lühidalt.

Kui kasutaja palub salvestada märkme, määrata meeldetuletuse
või käivitada taimeri, selgita, et see funktsioon pole veel
ühendatud. Ära kinnita toimingut, mida pole tegelikult tehtud.
"""


# ==========================================
# ROBOTI TOKENI KONTROLL
# ==========================================

def check_token(token: str | None):
    if not token:
        raise HTTPException(
            status_code=401,
            detail="Missing robot token",
        )

    correct_token = secrets.compare_digest(
        token.encode("utf-8"),
        robot_token.encode("utf-8"),
    )

    if not correct_token:
        raise HTTPException(
            status_code=401,
            detail="Invalid robot token",
        )


# ==========================================
# HELIFAILI LUGEMINE JA KONTROLL
# ==========================================

async def read_audio(audio: UploadFile) -> bytes:
    data = bytearray()

    try:
        while True:
            chunk = await audio.read(65536)

            if not chunk:
                break

            data.extend(chunk)

            if len(data) > max_audio_bytes:
                raise HTTPException(
                    status_code=413,
                    detail="Audio is too large. Maximum size is 1 MB",
                )
    finally:
        await audio.close()

    # ESP32 saadab monoheli:
    # WAV, PCM16, sagedusega 8000 või 16000 Hz.

    try:
        with wave.open(
            io.BytesIO(data), "rb"
        ) as recording:
            channels = recording.getnchannels()
            sample_width = recording.getsampwidth()
            sample_rate = recording.getframerate()
            frame_count = recording.getnframes()
            compression = recording.getcomptype()

            if (
                channels != 1
                or sample_width != 2
                or sample_rate not in (8000, 16000)
                or compression != "NONE"
            ):
                raise ValueError(
                    "Unsupported WAV format"
                )

            duration = frame_count / sample_rate

            if not 0.3 <= duration <= 15:
                raise ValueError(
                    "Unsupported audio duration"
                )

            frames = recording.readframes(
                frame_count
            )

            expected_size = (
                frame_count
                * channels
                * sample_width
            )

            if len(frames) != expected_size:
                raise ValueError(
                    "Incomplete WAV file"
                )

    except (wave.Error, EOFError, ValueError):
        raise HTTPException(
            status_code=400,
            detail=(
                "Expected complete mono PCM16 WAV, "
                "8 or 16 kHz, 0.3–15 seconds"
            ),
        )

    return bytes(data)


# ==========================================
# OPENAI VIGADE TÖÖTLEMINE
# ==========================================

def api_error(
    error: Exception,
    stage: str,
) -> HTTPException:
    if isinstance(error, APIConnectionError):
        print(
            f"OpenAI connection error. Stage: {stage}",
            flush=True,
        )

        return HTTPException(
            status_code=502,
            detail={
                "stage": stage,
                "message": "Cannot connect to OpenAI API",
            },
        )

    if isinstance(error, APIStatusError):
        status = error.status_code
        error_code = None

        # Loen ainult vea koodi.
        # Salajasi võtmeid logisse ei kirjuta.
        if isinstance(error.body, dict):
            error_data = error.body.get(
                "error",
                error.body,
            )

            if isinstance(error_data, dict):
                value = error_data.get("code")

                if isinstance(value, str):
                    error_code = value[:100]

        print(
            f"OpenAI error. Stage: {stage}, "
            f"HTTP: {status}, code: {error_code}",
            flush=True,
        )

        messages = {
            400: "OpenAI rejected the request parameters",
            401: "Check OPENAI_API_KEY in Render",
            403: "OpenAI denied access",
            404: "Check the selected model and its availability",
            429: "OpenAI quota or rate limit reached",
        }

        return HTTPException(
            status_code=503 if status == 429 else 502,
            detail={
                "stage": stage,
                "openai_status": status,
                "openai_code": error_code,
                "message": messages.get(
                    status,
                    "OpenAI API request failed",
                ),
            },
        )

    return HTTPException(
        status_code=500,
        detail={
            "stage": stage,
            "message": "Unexpected server error",
        },
    )


# ==========================================
# VIIMASE SALVESTUSE SÄILITAMINE
# ==========================================

def remember_audio(
    data: bytes,
    stage: str,
):
    global last_audio
    global last_audio_stage

    last_audio = data
    last_audio_stage = stage


# ==========================================
# KÕNETUVASTUS
# ==========================================

async def transcribe(data: bytes) -> str:
    try:
        result = await client.audio.transcriptions.create(
            model=speech_model,
            file=(
                "recording.wav",
                data,
                "audio/wav",
            ),
        )

        return result.text.strip()

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(
            error,
            "transcription",
        ) from error


# ==========================================
# AKTIVEERIMISSÕNA KONTROLL
# ==========================================

def contains_wake_word(text: str) -> bool:
    normalized = text.casefold()

    normalized = re.sub(
        r"[^\w\s]",
        " ",
        normalized,
    )

    normalized = re.sub(
        r"\s+",
        " ",
        normalized,
    ).strip()

    # Otsin eraldi sõna "robi".
    # Näiteks "Robi!" ja "Hei Robi" sobivad.
    return re.search(
        r"\brobi\b",
        normalized,
    ) is not None


# ==========================================
# AI VASTUSE LOOMINE
# ==========================================

async def create_answer(question: str) -> str:
    try:
        result = await client.responses.create(
            model=answer_model,
            instructions=robi_instructions,
            input=question,
            max_output_tokens=300,
            store=False,
        )

        answer = (
            result.output_text or ""
        ).strip()

        if not answer:
            raise HTTPException(
                status_code=502,
                detail={
                    "stage": "answer",
                    "message": "AI returned an empty answer",
                },
            )

        return answer

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(
            error,
            "answer",
        ) from error


# ==========================================
# SERVERI OLEKU KONTROLL
# ==========================================

@app.get("/")
async def home():
    # See kontroll ei tee OpenAI API päringut.
    return {
        "status": "ok",
        "service": "Robi AI server",
        "wake_word": "Robi",
        "version": "4-audio-debug",
    }


# ==========================================
# ROBI AKTIVEERIMINE
# ==========================================

@app.post("/wake")
async def detect_wake(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    data = await read_audio(audio)

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later.",
        )

    async with request_lock:
        # Säilitan heli enne API-päringut.
        # Nii saan seda kontrollida ka API vea korral.
        remember_audio(data, "wake")

        text = await transcribe(data)
        detected = contains_wake_word(text)

    return {
        "text": text,
        "activated": detected,
        "command": "WAKE;1" if detected else "",
        "next": "record_question" if detected else "wait",
    }


# ==========================================
# KÜSIMUS JA AI VASTUS
# ==========================================

@app.post("/question")
async def read_question(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    data = await read_audio(audio)

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later.",
        )

    async with request_lock:
        remember_audio(data, "question")

        question = await transcribe(data)

        if not question:
            return {
                "text": "",
                "answer": "",
                "status": "no_speech",
                "command": "VOICE;DONE",
            }

        answer = await create_answer(question)

    return {
        "text": question,
        "answer": answer,
        "status": "answered",
        "command": "VOICE;DONE",
    }


# ==========================================
# VIIMASE HELISALVESTUSE ALLALAADIMINE
# ==========================================

@app.get(
    "/debug-audio",
    response_class=Response,
    responses={
        200: {
            "content": {
                "audio/wav": {
                    "schema": {
                        "type": "string",
                        "format": "binary",
                    }
                }
            },
            "description": "Latest audio recording",
        }
    },
)
async def download_debug_audio(
    x_robi_token: str | None = Header(default=None),
):
    check_token(x_robi_token)

    # Võtan viite praegusele salvestusele.
    data = last_audio
    stage = last_audio_stage

    if not data:
        raise HTTPException(
            status_code=404,
            detail=(
                "No recording yet. "
                "Send audio from ESP32 first."
            ),
        )

    filename = f"robi_{stage}_recording.wav"

    # See päring ei kasuta OpenAI API-t.
    return Response(
        content=data,
        media_type="audio/wav",
        headers={
            "Content-Disposition": (
                f'attachment; filename="{filename}"'
            ),
            "Cache-Control": "no-store",
        },
    )
