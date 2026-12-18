import { SITE_TEXT } from "./siteText";

export const USER = {
  username: "storm_tuff",
  id: "1078809378460811264",
  avatar:
    "https://cdn.discordapp.com/avatars/1078809378460811264/f6decce739d85a536054fd589e51cb17.webp?size=2048",
} as const;

export const LOVED_USER = {
  username: "monodistx10",
  id: "1330435022921924619",
  avatar:
    "https://cdn.discordapp.com/avatars/1330435022921924619/84ecd401d8d71aac7d51d4cf63a97602.webp?size=2048",
} as const;

export const PROFILE_URL = `https://discord.com/users/${USER.id}`;
export const LOVED_PROFILE_URL = `https://discord.com/users/${LOVED_USER.id}`;
export const SERVER_INVITE = "https://discord.gg/7REzYdJ35h";
const DISCORD_EPOCH = 1420070400000n;

export function decodeSnowflake(id: string) {
  const snowflake = BigInt(id);
  const timestamp = Number((snowflake >> 22n) + DISCORD_EPOCH);
  return {
    created: new Date(timestamp),
    timestamp,
    workerId: Number((snowflake >> 17n) & 31n),
    processId: Number((snowflake >> 12n) & 31n),
    increment: Number(snowflake & 4095n),
  };
}

export const account = decodeSnowflake(USER.id);
export const lovedAccount = decodeSnowflake(LOVED_USER.id);
export const lovedCreatedLong = lovedAccount.created.toLocaleDateString("en-US", {
  year: "numeric",
  month: "long",
  day: "numeric",
});

export const createdLong = account.created.toLocaleDateString("en-US", {
  year: "numeric",
  month: "long",
  day: "numeric",
});

export const createdShort = account.created.toLocaleDateString("en-US", {
  year: "numeric",
  month: "short",
  day: "numeric",
});

export function accountAge(from: Date, now = new Date()) {
  let years = now.getFullYear() - from.getFullYear();
  let months = now.getMonth() - from.getMonth();
  let days = now.getDate() - from.getDate();

  if (days < 0) {
    months -= 1;
    days += new Date(now.getFullYear(), now.getMonth(), 0).getDate();
  }
  if (months < 0) {
    years -= 1;
    months += 12;
  }

  return { years, months, days };
}

export function formatAge(from: Date, now = new Date()) {
  const { years, months, days } = accountAge(from, now);
  return [
    years ? `${years} ${years === 1 ? "year" : "years"}` : null,
    months ? `${months} ${months === 1 ? "month" : "months"}` : null,
    `${days} ${days === 1 ? "day" : "days"}`,
  ]
    .filter(Boolean)
    .join(", ");
}

export const profileSummary = [
  SITE_TEXT.connect.summaryHandle.replace("{handle}", USER.username),
  SITE_TEXT.connect.summaryId.replace("{id}", USER.id),
  SITE_TEXT.connect.summaryProfile.replace("{url}", PROFILE_URL),
  SITE_TEXT.connect.summaryJoined.replace("{date}", createdLong),
  SITE_TEXT.connect.summaryPfp.replace("{url}", USER.avatar),
].join("\n");
