import asyncio
import io
import os
import re
import secrets
import wave

from fastapi import FastAPI, File, Header, HTTPException, UploadFile
from openai import AsyncOpenAI, APIConnectionError, APIStatusError


# ==========================================
# SEADED
# ==========================================

# Võtmed salvestan Renderi keskkonnamuutujatesse.
# GitHubi ega ESP32 ekraani koodi OpenAI võtit ei lisa.

api_key = os.environ["OPENAI_API_KEY"].strip()
robot_token = os.environ["ROBI_TOKEN"].strip()

if not api_key:
    raise RuntimeError("OPENAI_API_KEY is empty")

if len(robot_token) < 24:
    raise RuntimeError(
        "ROBI_TOKEN must contain at least 24 characters"
    )

# Kõne tekstiks muutmiseks kasutan eraldi mudelit.
speech_model = os.getenv(
    "TRANSCRIBE_MODEL",
    "gpt-4o-mini-transcribe"
)

# Vastuse koostamiseks kasutan tekstimudelit.
answer_model = os.getenv(
    "AI_MODEL",
    "gpt-4.1-mini"
)

client = AsyncOpenAI(
    api_key=api_key,
    timeout=45.0,
    max_retries=0
)

app = FastAPI(title="Robi AI server")

# Töötlen korraga ühte roboti päringut.
request_lock = asyncio.Lock()

max_audio_bytes = 1024 * 1024


# ==========================================
# ROBI VASTAMISE JUHISED
# ==========================================

robi_instructions = """
Sa oled Robi, sõbralik lauapealne tehisintellektil põhinev assistent.

Vasta kasutaja küsimuse keeles.
Kasuta lihtsat ja arusaadavat sõnastust.
Vasta tavaliselt 1–3 lühikese lausega, sest vastus kuvatakse
väikesel ekraanil ja hiljem loetakse ette.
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
    if not token or not secrets.compare_digest(
        token,
        robot_token
    ):
        raise HTTPException(
            status_code=401,
            detail="Invalid robot token"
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
                    detail="Audio is too large"
                )
    finally:
        await audio.close()

    # ESP32 saadab monoheli WAV-vormingus:
    # PCM16, sagedusega 8000 või 16000 Hz.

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
                raise ValueError("Unsupported audio duration")

            frames = recording.readframes(frame_count)

            expected_size = (
                frame_count * channels * sample_width
            )

            if len(frames) != expected_size:
                raise ValueError("Incomplete WAV file")

    except (wave.Error, EOFError, ValueError):
        raise HTTPException(
            status_code=400,
            detail=(
                "Expected complete mono PCM16 WAV, "
                "8 or 16 kHz, 0.3–15 seconds"
            )
        )

    return bytes(data)


# ==========================================
# OPENAI VIGADE TÖÖTLEMINE
# ==========================================

def api_error(error: Exception) -> HTTPException:
    if isinstance(error, APIConnectionError):
        return HTTPException(
            status_code=502,
            detail="Cannot connect to OpenAI API"
        )

    if isinstance(error, APIStatusError):
        status = error.status_code

        # Kuvan vea staatuse, kuid mitte salajasi võtmeid.
        print(
            f"OpenAI request failed. HTTP status: {status}",
            flush=True
        )

        messages = {
            400: "OpenAI rejected the request parameters",
            401: "OpenAI API key is invalid or revoked",
            403: "OpenAI denied access to this resource",
            404: "OpenAI model or resource was not found",
            429: "OpenAI quota or rate limit reached"
        }

        message = messages.get(
            status,
            "OpenAI API request failed"
        )

        return HTTPException(
            status_code=503 if status == 429 else 502,
            detail=f"{message}. OpenAI HTTP status: {status}"
        )

    return HTTPException(
        status_code=500,
        detail="Unexpected server error"
    )

# ==========================================
# KÕNETUVASTUS
# ==========================================

async def transcribe(data: bytes) -> str:
    try:
        result = await client.audio.transcriptions.create(
            model=speech_model,
            file=("recording.wav", data, "audio/wav")
        )

        return result.text.strip()

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(error) from error


# ==========================================
# AKTIVEERIMISSÕNA KONTROLL
# ==========================================

def contains_wake_word(text: str) -> bool:
    # Muudan teksti väiketähtedeks ja eemaldan kirjavahemärgid.
    normalized = text.casefold()
    normalized = re.sub(r"[^\w\s]", " ", normalized)
    normalized = re.sub(r"\s+", " ", normalized).strip()

    # Otsin eraldi sõna "robi".
    # Näiteks "Robi!", "Robi" ja "Hei Robi" sobivad.
    # Sõna "robot" ei sobi.
    return re.search(r"\brobi\b", normalized) is not None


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
            store=False
        )

        answer = result.output_text.strip()

        if not answer:
            raise HTTPException(
                status_code=502,
                detail="AI returned an empty answer"
            )

        return answer

    except (APIConnectionError, APIStatusError) as error:
        raise api_error(error) from error


# ==========================================
# SERVERI OLEKU KONTROLL
# ==========================================

@app.get("/")
async def home():
    # See kontroll ei tee tasulist OpenAI päringut.
    return {
        "status": "ok",
        "service": "Robi AI server",
        "wake_word": "Robi",
        "version": "2"
    }


# ==========================================
# ROBI AKTIVEERIMINE
# ==========================================

@app.post("/wake")
async def detect_wake(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None)
):
    check_token(x_robi_token)

    data = await read_audio(audio)

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later."
        )

    async with request_lock:
        text = await transcribe(data)
        detected = contains_wake_word(text)

    return {
        "text": text,
        "activated": detected,
        "command": "WAKE;1" if detected else "",
        "next": "record_question" if detected else "wait"
    }


# ==========================================
# KÜSIMUSE TUVASTAMINE JA AI VASTUS
# ==========================================

@app.post("/question")
async def read_question(
    audio: UploadFile = File(...),
    x_robi_token: str | None = Header(default=None)
):
    check_token(x_robi_token)

    data = await read_audio(audio)

    if request_lock.locked():
        raise HTTPException(
            status_code=429,
            detail="Server is busy. Try again later."
        )

    async with request_lock:
        # Kõigepealt muudan kasutaja kõne tekstiks.
        question = await transcribe(data)

        if not question:
            return {
                "text": "",
                "answer": "",
                "status": "no_speech",
                "command": "VOICE;DONE"
            }

        # Seejärel saadan küsimuse AI-le.
        answer = await create_answer(question)

    return {
        "text": question,
        "answer": answer,
        "status": "answered",
        "command": "VOICE;DONE"
    }
