import asyncio
import io
import os
import re
import secrets
import wave

from fastapi import FastAPI, File, Header, HTTPException, UploadFile
from openai import AsyncOpenAI, APIConnectionError, APIStatusError


# Võtmed lisan Renderi keskkonnamuutujatesse.
# GitHubi neid ei kirjuta.
api_key = os.environ["OPENAI_API_KEY"]
robot_token = os.environ["ROBI_TOKEN"]

if len(robot_token) < 24:
    raise RuntimeError("ROBI_TOKEN must contain at least 24 characters")


# Mudeli saan hiljem Renderi seadetes muuta.
model_name = os.getenv(
    "TRANSCRIBE_MODEL",
    "gpt-4o-mini-transcribe"
)

client = AsyncOpenAI(
    api_key=api_key,
    timeout=45.0,
    max_retries=0
)

app = FastAPI(title="Robi server")

# Töötlen korraga ühte helisalvestist.
audio_lock = asyncio.Lock()

max_audio_bytes = 1024 * 1024


def check_token(token: str | None):
    # Kontrollin, kas päring tuli minu robotilt.
    if not token or not secrets.compare_digest(token, robot_token):
        raise HTTPException(
            status_code=401,
            detail="Invalid robot token"
        )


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
                    detail="Audio is too large"
                )
    finally:
        await audio.close()

    # ESP32 saadab WAV-vormingus monoheli:
    # 16-bit PCM, 8000 või 16000 Hz.
    try:
        with wave.open(io.BytesIO(data), "rb") as recording:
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
                raise ValueError("Unsupported WAV format")

            duration = frame_count / sample_rate

            if not 0.3 <= duration <= 15:
                raise ValueError("Audio must last 0.3 to 15 seconds")

            frames = recording.readframes(frame_count)

            if len(frames) != frame_count * channels * sample_width:
                raise ValueError("Incomplete WAV file")

    except (wave.Error, EOFError, ValueError):
        raise HTTPException(
            status_code=400,
            detail="Expected complete mono PCM16 WAV, 8 or 16 kHz, 0.3–15 s"
        )

    return bytes(data)


async def transcribe(data: bytes) -> str:
    if audio_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later."
        )

    async with audio_lock:
        try:
            result = await client.audio.transcriptions.create(
                model=model_name,
                file=("recording.wav", data, "audio/wav")
            )

            return result.text.strip()

        except APIConnectionError:
            raise HTTPException(
                status_code=502,
                detail="Cannot reach transcription API"
            )

        except APIStatusError as error:
            if error.status_code == 429:
                raise HTTPException(
                    status_code=503,
                    detail="API quota or rate limit reached"
                )

            raise HTTPException(
                status_code=502,
                detail="Transcription API request failed"
            )


def contains_wake_word(text: str) -> bool:
    # Eemaldan kirjavahemärgid.
    # Näiteks "Hei, Robi!" muutub kujule "hei robi".
    normalized = text.casefold()
    normalized = re.sub(r"[^\w\s]", " ", normalized)
    normalized = re.sub(r"\s+", " ", normalized).strip()

    return re.search(r"\bhei\s+robi\b", normalized) is not None


@app.get("/")
async def home():
    # See kontroll ei saada tasulist API-päringut.
    return {
        "status": "ok",
        "service": "Robi speech server"
    }


@app.post("/wake")
async def detect_wake(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None)
):
    check_token(x_robi_token)

    data = await read_audio(audio)
    text = await transcribe(data)

    detected = contains_wake_word(text)

    return {
        "text": text,
        "activated": detected,
        "command": "WAKE;1" if detected else "",
        "next": "record_question" if detected else "wait"
    }


@app.post("/question")
async def read_question(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None)
):
    check_token(x_robi_token)

    data = await read_audio(audio)
    text = await transcribe(data)

    # Praegu tagastan ainult tuvastatud küsimuse.
    # AI vastuse loomise lisan järgmises etapis.
    return {
        "text": text,
        "status": "transcribed",
        "command": "VOICE;DONE"
    }
