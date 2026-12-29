export async function fetchReferrer(name) {
  const { referrer } = await import(`./referrer-checker.py?name=${name}`);
  return referrer;
}
